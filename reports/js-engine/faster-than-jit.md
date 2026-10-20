# Can an interpreter without a JIT beat V8 with one? (queue item #48, research draft)

2026-10-20, worker w-cbd18a. No product code: everything here is under `reports/js-engine/`. Measured numbers are
from this VM (x86_64, 2 cores, shared with another queue worker, so load average 1-5 during runs) and say so where
they appear; anything not measured is labelled **hypothesis**. Published numbers carry their source in brackets
([S1] etc., list at the end).

Inputs read: `reports/speedometer/js-speed.md`, `reports/speedometer/phone-m9-vs-chrome.md`, NOTES.md "Milestone 8
verdict" (NOTES.md:307), PROGRESS.md:1207-1250 (host phase split), `vendor/quickjs-ng` v0.17.0, the Speedometer 3.1
runner in `tests/fixtures/speedometer/resources/`.

## Executive summary

The question splits in two, and the answers are different.

**On Octane-style hot code, no.** A JIT's lead there is 4-370x in our micro-benchmarks (warm, steady state) and comes
from things an interpreter cannot do by construction: unboxed doubles and integers in machine registers, speculative
inlining of calls, and escape analysis that deletes allocations outright. No interpreter technique in the
literature closes a 10x gap; published interpreter-over-interpreter gains are 1.25-1.7x for specialization and
inline caches [S6][S7] and 1.3x for a generated interpreter over LuaJIT's hand-written one [S14].

**On Speedometer-style work, the JIT's lead is much smaller than our 22x headline, and it is not where most of our
phone gap comes from.** V8's own numbers: on Speedometer, Sparkplug (a non-optimizing baseline compiler) is +41 %
over Ignition and TurboFan alone 1.5x over Ignition [S2]; turning every JIT off cost Speedometer 2.0 about 40 %,
half of it from the regex engine going interpreted [S3]. So on this kind of code V8-with-JIT is worth roughly
**1.7x** over V8's own interpreter, not 22x. Our measurement puts QuickJS at **1.7x behind Ignition by geomean**
on Speedometer-shaped micro-benchmarks, at parity on property access and calls, and 2.2-6.5x behind on runtime
work: closure creation, spread calls, JSON, regex, template strings, object allocation, Map-heavy object graphs.
The phone gap per workload is 1.67-6.12x [phone-m9-vs-chrome.md], with DOM, style and layout inside it.

What that means, in order of gain per unit of effort (my judgement, from the measurements below):

1. **Know where the phone's time goes first** (days). JS interpreter vs DOM bindings vs style/layout per workload,
   with counters in a timing build. Without it every item below is a guess. Already the next step in
   PROGRESS.md:1248.
2. **Fix the QuickJS runtime library, not the dispatch loop** (weeks). The measured gaps to Ignition are in
   allocation, closures, spread, JSON, regex and string building. These are C functions in quickjs.c; each is a
   local change with a micro-benchmark that already exists here. Expected: bring those rows from 2.2-6.5x to
   ~1.5x of Ignition (hypothesis). This is the cheapest route to Ignition parity on Speedometer-shaped code.
3. **Inline caches with quickening for property access and calls** (weeks to a month). Published interpreter
   gains of this kind are 1.25x average [S6] to 1.71x max [S7]; a QuickJS derivative with a faster interpreter
   and a tracing GC reports +28 % on Octane [S9]. Our property-access micro-benchmarks are already at Ignition
   parity, so this is how an interpreter gets *ahead* of Ignition, not how it catches up.
4. **Per-URL bytecode cache across visits** (days). Measured: QuickJS compiles the Speedometer bundles in
   29-112 ms each and reads their bytecode back in 0.8-7.9 ms (15-35x). V8's lazy compile is 8-44 ms and its code
   cache 0.2-7 ms. This beats V8 at nothing on Speedometer (script loading is outside the timed steps), but it
   removes the place where we are *worst* against V8 on real page loads: eager whole-file compile.
5. **Ahead-of-time compiled known libraries (React, jQuery... pinned by hash) shipped as native code** (months,
   and the gain is bounded). Legal on Android, and not a JIT. Without type feedback it is a Sparkplug-class
   compiler run ahead of time: the published ceiling for that on Speedometer is +41 % over an interpreter [S2].
   Real-world hit rate would be low (libraries are bundled into per-site chunks with per-site hashes).

Where an interpreter **can** match or beat V8 today, measured or published: first execution of code including its
compile (measured: QuickJS takes 0.57x of V8's time, geomean of 23 micro-benchmarks, compile included), memory (no machine code, no feedback vectors: V8's lite mode saved
22 % heap [S4]), script compile on repeat visits (bytecode cache), and code that never gets hot, which on
Speedometer is most of it, since every iteration reloads the workload in a fresh iframe
(`benchmark-runner.mjs:501-510`) and each step runs a few to a hundred milliseconds.

Where it **cannot**: hot numeric loops (QuickJS 14-28x behind V8 warm, measured), monomorphic property access in
hot loops (21x), allocation that a JIT's escape analysis removes (37-128x), spread/arguments plumbing an optimizer
inlines away (374x). Octane-style code stays a JIT's game.

Bottom line: **beating Chrome's Speedometer total with an interpreter on the owner's phone is not a realistic
target** (hypothesis, but grounded: V8's JIT is worth ~1.7x there and our C core would have to beat Blink's
DOM/style/layout by more than that on top of an interpreter at Ignition parity). **Beating Chrome on individual
DOM-bound workloads, on memory, and on first-visit and repeat-visit page load is realistic.** The owner's phone
(SM-S721B, a Galaxy S24 FE per the model number) is not a low-end device, so V8 there has spare cores for background
compilation and no memory-pressure handicap.

## 0. What the gap is made of (measured on this host)

`bench/micro.js` runs 23 micro-benchmarks, byte-identical under the vendored QuickJS (built privately in /tmp,
`bench/run.sh`) and node v24.22.0 in four configurations: default (all tiers), `--jitless` (Ignition only, and
V8's regex interpreter), Sparkplug-only (`--no-maglev --no-turbofan`) and `--max-lazy`. Three numbers per
benchmark: warm (per-unit time after calibration, median of 7 samples of >= 50 ms), cold (first call at a small
size), and cold-with-compile (indirect eval of the function's source, then the first call: the fair cold number,
since QuickJS compiles a file eagerly before running it and V8 compiles each function lazily on first call).
Medians of 3 rounds, engines alternating within each round.

Run: `logs/101712-micro2.log` (host: x86_64, 2 cores, load 1.58 2.37 2.10, QuickJS cc clang version 22.1.8, node v24.22.0). Units differ per row; compare across a row only. Cold numbers are single sub-millisecond samples per round and are noisy (some V8 default cold values include a tier-up); read their geomean, not single cells.

#### warm (steady state), us/unit, median of 3 rounds

| benchmark | quickjs | v8 | v8-jitless | v8-sparkplug | v8-max-lazy | QJS / v8 | QJS / v8-jitless | QJS / v8-sparkplug | QJS / v8-max-lazy |
|---|---|---|---|---|---|---|---|---|---|
| prop_monomorphic | 0.09073 | 0.0042 | 0.07999 | 0.068 | 0.00415 | 21.60 | 1.13 | 1.33 | 21.86 |
| prop_polymorphic4 | 0.05972 | 0.00435 | 0.05838 | 0.04831 | 0.00439 | 13.73 | 1.02 | 1.24 | 13.60 |
| prop_megamorphic | 0.05638 | 0.01344 | 0.06183 | 0.0504 | 0.01313 | 4.19 | 0.91 | 1.12 | 4.29 |
| proto_chain_method | 0.1253 | 0.02572 | 0.1119 | 0.09125 | 0.0256 | 4.87 | 1.12 | 1.37 | 4.89 |
| call_small_function | 0.07239 | 0.00547 | 0.06588 | 0.04238 | 0.00532 | 13.23 | 1.10 | 1.71 | 13.61 |
| closure_counter | 0.08487 | 0.0047 | 0.09359 | 0.05977 | 0.00451 | 18.06 | 0.91 | 1.42 | 18.82 |
| closure_create | 0.4277 | 0.00335 | 0.1176 | 0.07757 | 0.00333 | 127.66 | 3.64 | 5.51 | 128.43 |
| arguments_spread_call | 0.6654 | 0.00178 | 0.1028 | 0.06848 | 0.00175 | 373.83 | 6.47 | 9.72 | 380.24 |
| numeric_int_loop | 0.04383 | 0.00156 | 0.05124 | 0.04099 | 0.0018 | 28.10 | 0.86 | 1.07 | 24.35 |
| numeric_float_loop | 0.04411 | 0.00295 | 0.07378 | 0.05764 | 0.00297 | 14.95 | 0.60 | 0.77 | 14.85 |
| typed_array_sum | 0.04935 | 0.00183 | 0.06835 | 0.05357 | 0.00184 | 26.97 | 0.72 | 0.92 | 26.82 |
| string_concat_plus | 0.3605 | 0.1341 | 0.2237 | 0.1724 | 0.1235 | 2.69 | 1.61 | 2.09 | 2.92 |
| string_array_join | 0.3452 | 0.1384 | 0.2242 | 0.2194 | 0.1464 | 2.49 | 1.54 | 1.57 | 2.36 |
| template_literal_html | 0.7183 | 0.1003 | 0.3256 | 0.2824 | 0.1001 | 7.16 | 2.21 | 2.54 | 7.18 |
| string_replace_regex | 15.04 | 1.814 | 3.939 | 2.493 | 1.803 | 8.29 | 3.82 | 6.03 | 8.34 |
| string_index_compare | 0.3139 | 0.0414 | 0.2063 | 0.1863 | 0.04201 | 7.58 | 1.52 | 1.68 | 7.47 |
| array_push_index | 0.1578 | 0.03229 | 0.1457 | 0.1247 | 0.03504 | 4.89 | 1.08 | 1.27 | 4.50 |
| array_map_filter_reduce | 0.2211 | 0.01014 | 0.08397 | 0.07111 | 0.01001 | 21.81 | 2.63 | 3.11 | 22.09 |
| alloc_small_objects | 0.3586 | 0.00959 | 0.1228 | 0.09889 | 0.00951 | 37.40 | 2.92 | 3.63 | 37.71 |
| dom_graph_build | 796.7 | 40.15 | 196.9 | 167.7 | 39.74 | 19.84 | 4.05 | 4.75 | 20.05 |
| dom_graph_walk | 351.6 | 27.94 | 227.8 | 168.8 | 26.82 | 12.59 | 1.54 | 2.08 | 13.11 |
| vdom_keyed_diff | 347 | 18.1 | 90.9 | 78.48 | 18.2 | 19.17 | 3.82 | 4.42 | 19.07 |
| json_roundtrip | 355.7 | 77.79 | 77.44 | 76.18 | 76.09 | 4.57 | 4.59 | 4.67 | 4.67 |
| geomean |  |  |  |  |  | 13.94 | 1.73 | 2.18 | 13.93 |

#### cold (first call, small size, compile excluded for QuickJS), ms, median of 3 rounds

| benchmark | quickjs | v8 | v8-jitless | v8-sparkplug | v8-max-lazy | QJS / v8 | QJS / v8-jitless | QJS / v8-sparkplug | QJS / v8-max-lazy |
|---|---|---|---|---|---|---|---|---|---|
| prop_monomorphic | 0.2001 | 0.7429 | 0.3066 | 0.2811 | 1.114 | 0.27 | 0.65 | 0.71 | 0.18 |
| prop_polymorphic4 | 0.1391 | 0.26 | 0.2502 | 0.2669 | 0.2602 | 0.54 | 0.56 | 0.52 | 0.53 |
| prop_megamorphic | 0.1483 | 1.038 | 0.2664 | 0.2696 | 0.3895 | 0.14 | 0.56 | 0.55 | 0.38 |
| proto_chain_method | 0.2571 | 0.7462 | 0.3924 | 0.4347 | 0.4941 | 0.34 | 0.66 | 0.59 | 0.52 |
| call_small_function | 0.1415 | 2.085 | 0.2941 | 0.1795 | 1.47 | 0.07 | 0.48 | 0.79 | 0.10 |
| closure_counter | 0.1621 | 0.8648 | 0.2678 | 0.2767 | 0.5381 | 0.19 | 0.61 | 0.59 | 0.30 |
| closure_create | 0.2098 | 0.2767 | 0.1299 | 0.1682 | 0.226 | 0.76 | 1.62 | 1.25 | 0.93 |
| arguments_spread_call | 0.3236 | 0.3527 | 0.1317 | 0.1354 | 0.1674 | 0.92 | 2.46 | 2.39 | 1.93 |
| numeric_int_loop | 0.2093 | 0.8044 | 0.3454 | 0.3121 | 0.4329 | 0.26 | 0.61 | 0.67 | 0.48 |
| numeric_float_loop | 0.2125 | 1.565 | 0.3715 | 0.3937 | 1.81 | 0.14 | 0.57 | 0.54 | 0.12 |
| typed_array_sum | 0.3055 | 0.6565 | 0.4625 | 0.4232 | 1.286 | 0.47 | 0.66 | 0.72 | 0.24 |
| string_concat_plus | 0.1854 | 0.1314 | 0.1085 | 0.1023 | 0.097 | 1.41 | 1.71 | 1.81 | 1.91 |
| string_array_join | 0.1481 | 0.1895 | 0.1588 | 0.1687 | 0.1668 | 0.78 | 0.93 | 0.88 | 0.89 |
| template_literal_html | 0.1379 | 0.129 | 0.1142 | 0.1729 | 0.1326 | 1.07 | 1.21 | 0.80 | 1.04 |
| string_replace_regex | 2.964 | 0.8032 | 0.9334 | 0.6896 | 0.8811 | 3.69 | 3.18 | 4.30 | 3.36 |
| string_index_compare | 0.1524 | 0.1843 | 0.1728 | 0.1716 | 0.192 | 0.83 | 0.88 | 0.89 | 0.79 |
| array_push_index | 0.3064 | 1.954 | 0.2966 | 0.2881 | 0.7818 | 0.16 | 1.03 | 1.06 | 0.39 |
| array_map_filter_reduce | 0.1396 | 0.2425 | 0.2393 | 0.238 | 0.2207 | 0.58 | 0.58 | 0.59 | 0.63 |
| alloc_small_objects | 0.6994 | 0.5595 | 0.3081 | 0.3158 | 0.4058 | 1.25 | 2.27 | 2.21 | 1.72 |
| dom_graph_build | 0.7869 | 1.038 | 0.2434 | 0.2514 | 0.7216 | 0.76 | 3.23 | 3.13 | 1.09 |
| dom_graph_walk | 3.609 | 0.3036 | 1.063 | 0.8969 | 0.3727 | 11.89 | 3.39 | 4.02 | 9.68 |
| vdom_keyed_diff | 0.3359 | 0.3081 | 0.2879 | 0.4622 | 0.3014 | 1.09 | 1.17 | 0.73 | 1.11 |
| json_roundtrip | 0.4413 | 0.257 | 0.2568 | 0.2528 | 0.2207 | 1.72 | 1.72 | 1.75 | 2.00 |
| geomean |  |  |  |  |  | 0.60 | 1.08 | 1.07 | 0.73 |

#### cold incl. compile (eval of the source, then first call), ms, median of 3 rounds

| benchmark | quickjs | v8 | v8-jitless | v8-sparkplug | v8-max-lazy | QJS / v8 | QJS / v8-jitless | QJS / v8-sparkplug | QJS / v8-max-lazy |
|---|---|---|---|---|---|---|---|---|---|
| prop_monomorphic | 0.2712 | 1.794 | 0.3823 | 0.3892 | 1.737 | 0.15 | 0.71 | 0.70 | 0.16 |
| prop_polymorphic4 | 0.2492 | 0.3418 | 0.3273 | 0.3268 | 0.402 | 0.73 | 0.76 | 0.76 | 0.62 |
| prop_megamorphic | 0.2844 | 0.8732 | 0.7714 | 0.7733 | 1.428 | 0.33 | 0.37 | 0.37 | 0.20 |
| proto_chain_method | 0.403 | 0.9581 | 0.6056 | 0.6274 | 0.9554 | 0.42 | 0.67 | 0.64 | 0.42 |
| call_small_function | 0.2113 | 2.259 | 0.3363 | 0.3451 | 0.8036 | 0.09 | 0.63 | 0.61 | 0.26 |
| closure_counter | 0.2497 | 1.237 | 0.4543 | 0.6157 | 0.9367 | 0.20 | 0.55 | 0.41 | 0.27 |
| closure_create | 0.2806 | 0.56 | 0.2772 | 0.3087 | 0.6688 | 0.50 | 1.01 | 0.91 | 0.42 |
| arguments_spread_call | 0.4104 | 0.3227 | 0.2821 | 0.2936 | 0.5511 | 1.27 | 1.45 | 1.40 | 0.74 |
| numeric_int_loop | 0.2944 | 0.589 | 0.4404 | 0.4083 | 0.5282 | 0.50 | 0.67 | 0.72 | 0.56 |
| numeric_float_loop | 0.2834 | 1.196 | 0.9712 | 0.4683 | 1.074 | 0.24 | 0.29 | 0.61 | 0.26 |
| typed_array_sum | 0.4207 | 0.9506 | 0.606 | 0.596 | 1.018 | 0.44 | 0.69 | 0.71 | 0.41 |
| string_concat_plus | 0.3428 | 0.2483 | 0.2969 | 0.2861 | 0.2896 | 1.38 | 1.15 | 1.20 | 1.18 |
| string_array_join | 0.2203 | 0.3742 | 0.3467 | 0.3741 | 0.4118 | 0.59 | 0.64 | 0.59 | 0.53 |
| template_literal_html | 0.2364 | 0.2878 | 0.2822 | 0.3462 | 0.4344 | 0.82 | 0.84 | 0.68 | 0.54 |
| string_replace_regex | 3.058 | 1.282 | 1.126 | 0.9948 | 1.043 | 2.38 | 2.72 | 3.07 | 2.93 |
| string_index_compare | 0.2443 | 0.3849 | 0.3821 | 0.3474 | 0.4814 | 0.63 | 0.64 | 0.70 | 0.51 |
| array_push_index | 0.3898 | 1.062 | 0.4303 | 0.5581 | 1.102 | 0.37 | 0.91 | 0.70 | 0.35 |
| array_map_filter_reduce | 0.2614 | 0.4342 | 0.5906 | 0.4752 | 0.5019 | 0.60 | 0.44 | 0.55 | 0.52 |
| alloc_small_objects | 0.8261 | 3.01 | 0.5668 | 0.5829 | 0.7283 | 0.27 | 1.46 | 1.42 | 1.13 |
| dom_graph_build | 0.8732 | 0.7454 | 0.7027 | 0.7416 | 1.018 | 1.17 | 1.24 | 1.18 | 0.86 |
| dom_graph_walk | 3.527 | 1.212 | 1.32 | 1.188 | 1.153 | 2.91 | 2.67 | 2.97 | 3.06 |
| vdom_keyed_diff | 0.5706 | 0.5922 | 0.6159 | 0.6456 | 0.7932 | 0.96 | 0.93 | 0.88 | 0.72 |
| json_roundtrip | 0.5604 | 0.4802 | 0.6006 | 0.5052 | 0.5256 | 1.17 | 0.93 | 1.11 | 1.07 |
| geomean |  |  |  |  |  | 0.57 | 0.84 | 0.85 | 0.57 |

Reading (mine):

- **Interpreter core at Ignition parity.** Property access (mono/poly/megamorphic, prototype chain), small calls
  and integer/float loops are 0.6-1.3x of Ignition. QuickJS's `OP_get_field` has no inline cache, it hashes the
  atom into the shape's table and walks the prototype chain on every access (`vendor/quickjs-ng/quickjs.c:19587`,
  `find_own_property` at `quickjs.c:6836`); Ignition has inline caches and still loses nothing here, because its
  dispatch costs about the same. Dispatch is computed goto already (`quickjs.c:52`, `:18102`).
- **The runtime library is where QuickJS loses to Ignition**: spread calls, JSON, the keyed vdom diff, regex
  replace with a callback, DOM-like graph building (Map per node), closure creation, small-object allocation,
  template literals, map/filter/reduce. These run the same C (or C++) runtime code with or without a JIT, so
  every one of them is fixable without touching the interpreter design.
- **The JIT-only wins**: V8 warm is 14-28x ahead on numeric loops and typed arrays, ~21x on monomorphic property
  loads, 37x on short-lived allocation, 128x on closure creation and 374x on spread calls (the optimizer inlines
  the callee and never materializes the closure or the argument array). No interpreter design gets these back.
- **Cold code is where QuickJS already wins.** Compile included (the eval table), QuickJS's first call takes 0.57x
  of V8 default's time by geomean and 0.84x of Ignition's; it loses only on regex replace (2.4-3.1x), the
  recursive DOM-graph walk (2.7-3.1x), string `+=` (1.2-1.4x) and spread (1.3-1.5x). This is the "code that never
  gets hot" case and an interpreter is competitive there by construction: V8 runs that code in Ignition too,
  after a lazy compile and a feedback-vector allocation. Caveat: single sub-millisecond samples, noisy.
- `--max-lazy` changes nothing warm (as expected) and makes some first calls slower.

Compile vs bytecode load, the six largest Speedometer bundles (`bench/run.sh compile 10`, best of 10,
`logs/100947-compile.log`):

| file | KB | QJS compile ms | QJS bytecode KB (stripped) | QJS read ms | V8 compile ms (lazy) | V8 jitless compile ms | V8 code-cache compile ms | V8 cache KB |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| todomvc/architecture-examples/react-redux/dist/app.bundle.js | 166 | 28.87 | 191 | 0.84 | 8.15 | 8.94 | 0.38 | 30 |
| todomvc/architecture-examples/angular-complex/dist/main.db97198c6e808d8a.js | 228 | 47.75 | 331 | 1.70 | 13.20 | 13.19 | 0.24 | 1 |
| charts/dist/assets/chartjs-7fd89fd7.js | 423 | 32.06 | 306 | 1.75 | 14.45 | 15.80 | 2.88 | 160 |
| newssite/news-nuxt/dist/_nuxt/entry.30f4d106.js | 782 | 111.55 | 803 | 3.32 | 22.67 | 23.77 | 5.88 | 775 |
| editors/dist/assets/tiptap-95a40ba8.js | 809 | 42.96 | 875 | 3.05 | 19.87 | 20.45 | 3.11 | 689 |
| editors/dist/assets/codemirror-521de7ab.js | 1897 | 75.22 | 2696 | 7.86 | 44.07 | 40.17 | 7.06 | 2519 |

All times are best of n. QJS compiles every function eagerly; V8 compiles the top level and pre-parses inner functions.

QuickJS compiles every function of a file eagerly; V8 compiles the top level and pre-parses inner functions,
compiling each on first call. So QuickJS pays 2-5x more than V8 up front for the same file, and a bytecode cache
removes 93-97 % of that. V8's code cache only covers functions that had been compiled when the cache was made [S5],
which is why it is 1 KB for the Angular bundle (an IIFE webpack wrapper) and 2.5 MB for CodeMirror. Bytecode is
large: the stripped form is 1-1.4x the source size, with source text kept it is ~4.6x (Angular: 228 KB source,
1085 KB with source, 331 KB stripped).

Note on js-speed.md: it says QuickJS was built with "gcc 14 -O2". `tests/measure/js-speed/run.sh` sources
`~/tools/env.sh` and calls `cc`, which on this VM is `~/tools/bin/cc` = clang 22.1.8. The compiler matters more than that label suggests. Same QuickJS, same flags (`-O2`, the APK's defines),
warm micro-benchmarks, 3 alternating rounds (`logs/102242-gcc-vs-clang.log`): **clang 22 is 1.45x faster than
gcc 14** by geomean (clang/gcc 0.69, range 0.36-0.93). The NDK's clang 21 (the APK's compiler), built for the
host, is 1.10x slower than clang 22 (range 0.97-1.39, `logs/102545-ndk-clang-vs-clang22.log`). So the published
numbers in js-speed.md are clang numbers, the APK compiler is in the same class, and the LLVM-19 computed-goto
regression that inflated CPython's tail-call results [S11] does not show up here as a gcc-vs-clang loss (it may
still exist in absolute terms; I did not inspect the generated dispatch code). Host x86_64 only: arm64 code from
the same compilers was not measured. PGO could not be measured: the NDK ships its profile runtime only for
Android targets (`libclang_rt.profile-*-android.a`), so profiling needs a device run.

## 1. Interpreter design

### 1.1 Register vs stack bytecode

- **Mechanism.** A stack VM pushes operands, then operates (`get_loc a; get_loc b; add; put_loc c`); a register
  VM names them (`add c, a, b`). Fewer instructions means fewer dispatches; the cost is wider instructions.
  QuickJS is a stack VM. Ignition (register + accumulator [S13]), Hermes, JavaScriptCore's LLInt and Lua 5 are
  register VMs.
- **Published gain.** Translating JVM stack code to register code removed 46-47 % of executed VM instructions for
  25-26 % larger bytecode; run time fell 32 % with switch dispatch and 26.5 % with threaded dispatch [S10].
- **For QuickJS.** Our measured core is already at Ignition parity, so register bytecode is a way to get ahead of
  Ignition, not to catch up. **Hypothesis: 15-25 % on dispatch-bound code, ~0 on the runtime-bound rows** (which
  are the ones that lose).
- **Cost.** A rewrite of the bytecode emitter, the optimizer passes over bytecode, the interpreter, the bytecode
  reader/writer and the debugger/stack-trace mapping: most of quickjs.c's 65k lines are touched. Months.
- **Risk.** High. It forks QuickJS permanently; upstream fixes stop applying.

### 1.2 Dispatch: computed goto, tail calls (musttail)

- **Mechanism.** Each opcode handler becomes its own C function that tail-calls the next one through a table.
  The compiler allocates registers per handler and the hot state (pc, sp, frame) stays in argument registers.
- **Published gain.** CPython 3.14's tail-calling interpreter: first reported 10-15 %, which turned out to be
  mostly an LLVM 19 regression in the computed-goto baseline; against a fair baseline 1-5 % [S11], and the release
  notes say 3-5 % with PGO [S12]. Protobuf's upb parser got its big win from the same idea, but a parser has
  fewer, simpler handlers than a JS engine. Deegen's generated Lua interpreter is 31 % faster than LuaJIT's
  hand-written assembly interpreter [S14], but that combines tail calls with inline caches, type speculation in
  the interpreter and hidden-class objects; tail calls alone are not the 31 %.
- **For QuickJS.** It uses computed goto already (`quickjs.c:52`). **Hypothesis: 0-5 %.** The compiler matters
  more than the dispatch scheme here: measured on the host, the same QuickJS is 1.45x faster built with clang 22
  than with gcc 14, and the NDK's clang 21 is within 10 % of clang 22 (section 0). The LLVM-19 regression that
  inflated CPython's tail-call result does not show up as a clang loss for QuickJS.
- **Cost.** 252 opcodes (`quickjs-opcode.h`) moved into functions; exception unwinding and generators rely on the
  single big frame of `JS_CallInternal`. Weeks.
- **Risk.** Medium: clang-only attribute (fine for NDK), stack-depth behaviour changes.

### 1.3 Superinstructions

- **Mechanism.** Fuse frequent opcode pairs (`get_loc0; get_loc1` -> `get_loc0_loc1`) to save dispatches.
  QuickJS has some already: `OP_get_loc0_loc1` (`quickjs.c:18981`), short opcodes (`use_short_opcodes`,
  `quickjs.c:22344`), `get_field2`, `get_length`.
- **Gain.** **Hypothesis: 3-10 %** on interpreter-bound code from a profile-driven set (count pairs on the
  Speedometer bundles, add the top 10-20). No published number for JS specifically that I could verify.
- **Cost.** Days per batch, plus a pair-counting build. **Risk.** Low.

### 1.4 Quickening and inline caches on shapes

- **Mechanism.** QuickJS already has hidden classes ("shapes", hashed and shared, `quickjs.c:5597`), but no inline
  cache: `OP_get_field` looks the atom up in the shape's hash table and walks the prototype chain each time
  (`quickjs.c:19587-19620`). An inline cache stores (shape, slot index) next to the instruction: one pointer
  compare and one load on a hit. Quickening rewrites the generic opcode into a specialized one after it has seen
  a type (get_field -> get_field_own_slot / get_field_proto_slot; add -> add_int).
- **Published gains.** CPython 3.11's specializing adaptive interpreter (PEP 659): designed for 10-60 % [S6];
  shipped as ~25 % on pyperformance (3.11 release notes, cited from memory, not re-fetched). Inline caching plus
  quickening in an interpreter: up to 1.71x [S7]. PrimJS (QuickJS-based; template interpreter with stack caching,
  tracing GC instead of refcounts): +28 % Octane over QuickJS, self-reported on an M1 [S9]. quickjs-ng itself had
  an inline cache in 2024 (PR #609 reworked it; author's microbench 34 s -> 32 s) [S15]; v0.17 as vendored has
  none (no `JSInlineCache` in quickjs.c). I did not find the removal commit; worth reading before redoing it.
- **For us.** Our property micro-benchmarks are at Ignition parity *without* an IC, so the gain is getting ahead
  of Ignition on property-heavy code (React-Redux, jQuery: JS-bound on the host, PROGRESS.md:1244). The memory
  cost is real: PEP 659 budgets 4-6 bytes per instruction for caches [S6]; lazy allocation as quickjs-ng planned
  ("second-chance ICs") keeps cold code free of it. **Hypothesis: 1.2-1.5x on property-heavy framework code.**
- **Cost.** 2-4 weeks for get/put field + call targets, with invalidation on shape change and prototype mutation.
- **Risk.** Medium-high: stale-cache bugs are silent wrong answers. Needs test262 property suites as a gate.

### 1.5 Value layout: NaN-boxing vs QuickJS's 16-byte JSValue

- **Mechanism.** On 64-bit, QuickJS's `JSValue` is a 16-byte struct {union, int64 tag} (`quickjs.h:324`);
  NaN-boxing is used only on 32-bit (`quickjs.h:173`). NaN-boxing packs everything into 8 bytes: half the stack
  traffic, half the size of property slots and dense arrays, values in one register.
- **Sharp edge on Android.** NaN-boxing assumes pointers fit in 48 bits with the top bits free. Android 11+ on
  arm64 puts a tag in the top byte of heap pointers from the system allocator (Tagged Pointers / TBI, and MTE on
  devices that have it). Our QuickJS heap comes from the page arena (`src/c/js_seam.c:137-184`), whose chunks
  come from somewhere that may be tagged; the box must strip and restore, or the arena must map its own memory.
- **The cost that matters more is reference counting.** Every push of a heap value is `js_dup` (an increment),
  every pop a decrement with a branch to free (`quickjs.c:18975-18995`). NaN-boxing does not remove that.
- **Gain.** **Hypothesis: 5-15 %** from memory traffic on array- and object-heavy code. **Cost:** weeks (every
  `JS_VALUE_GET_*` use, every place that assumes the struct). **Risk:** medium-high (pointer tagging, doubles).

### 1.6 Monomorphic fast paths for calls

- **Mechanism.** A JS-to-JS call in QuickJS recurses through `JS_CallInternal` in C: a new C frame, argument
  copying into `arg_buf`, a fresh `var_buf`. A fast path for "callee is a plain bytecode function with enough
  arguments" that stays in the same C frame (as Lua and Hermes do) removes the C call overhead.
- **Measured.** `call_small_function` is 1.10x of Ignition, `proto_chain_method` 1.12x: plain calls are not the
  gap. `arguments_spread_call` is 6.5x behind Ignition and `closure_create` 3.6x: those are the call-adjacent
  paths to fix (spread goes through the generic iterator protocol; closure creation allocates var_refs).
- **Gain.** **Hypothesis: 2-4x on those two rows**, small elsewhere. **Cost:** days each. **Risk:** low-medium.

## 2. Ahead-of-time work

### 2.1 Bytecode snapshot of the prelude and frameworks

- **Today.** The prelude (our DOM glue in JS) is compiled once per process into stripped bytecode and read into
  every page's runtime (`src/c/js_web.c:47-80`; 127 KB source -> 30 KB bytecode, PROGRESS.md:1206 says 43.9 KB
  now). Modules of the prelude the same way (`js_web.c:100-155`).
- **Next step.** QuickJS has no heap snapshot (V8 deserializes a whole initialized heap at startup). Reading
  bytecode still re-runs the prelude's top level per page. A "build the prelude objects once, copy per page"
  scheme would need a QuickJS object-graph cloner. **Hypothesis: sub-millisecond per page; not a priority** until a
  profile says page creation is significant.

### 2.2 Bytecode cache per script URL across visits

- **Mechanism.** Key = (URL, response validator or content hash, engine build id); value = `JS_WriteObject`
  stripped bytecode on disk. Next visit: `JS_ReadObject` instead of `JS_Eval`. Chrome does the same with V8's
  code cache after the second visit [S5].
- **Measured (section 0).** 15-35x less time for the file: CodeMirror 75 ms -> 7.9 ms, Nuxt entry 112 ms ->
  3.3 ms, React-Redux 29 ms -> 0.8 ms (host, best of 10). On the phone, multiply by the phone/host ratio
  (unmeasured).
- **Does it help Speedometer?** No: workloads load inside `_prepareSuite` (`benchmark-runner.mjs:501-510`),
  outside the timed steps. It helps every real page load after the first, which is where QuickJS's eager compile
  is 2-5x slower than V8's lazy one.
- **Cost.** Days: a disk cache keyed by hash, invalidated by engine build id. **Risk:** low; stale bytecode is
  caught by the build-id check, and bytecode from disk is our own output (still verify a checksum: a corrupted
  file must not reach `JS_ReadObject`, which trusts its input).

### 2.3 Lazy function compilation

- **Mechanism.** Pre-parse inner functions (find their extent, check syntax) and compile them on first call, as
  V8 does. Most functions in a framework bundle never run on a given page.
- **Gain.** **Hypothesis: first-visit compile 2-4x faster** (our QuickJS/V8 compile ratio is 1.7-4.4x, and V8's
  number includes its own pre-parse). Bytecode memory falls by the share of never-called functions.
- **Cost.** Weeks: QuickJS's parser resolves closures (`var_refs`) at compile time across the whole file; lazy
  compile needs the enclosing scope chain kept until the inner function compiles. **Risk:** medium-high
  (scope-analysis bugs are wrong-variable bugs). The bytecode cache (2.2) gets most of the benefit on repeat
  visits for a fraction of the work, so do that first.

## 3. Static typing and ahead-of-time native code

- **Typed subsets (Static Hermes, AssemblyScript).** Static Hermes compiles *soundly typed* JS/TS/Flow to native
  code and changes some JS semantics to make the types sound (out-of-range reads throw) [S16]; it is not
  generally usable as of its last public talks, and the only third-party numbers I found are one interested
  party's single run [S17]. AssemblyScript is a separate language. **Neither applies to web pages**: pages ship
  untyped, minified JS whose types are not sound. They matter only for code *we* write (the prelude): if the
  prelude were TypeScript compiled to C, it would be ordinary native code in our .so.
- **AOT-compiling known library versions (React, jQuery, Lit, pinned by content hash) into the APK.**
  - *Is it a JIT?* No. The code is generated at build time and ships as a normal shared library. At runtime the
    browser hashes a script, finds a match, and calls precompiled functions instead of interpreting bytecode.
    Nothing is written to executable memory at runtime.
  - *Android rules.* Google Play forbids downloading executable code (.dex/.jar/.so) from outside Play, and exempts
    code run in an interpreter or VM such as JavaScript in a browser [S18]. Native code shipped inside the APK is
    from Play, so it is fine; downloading precompiled library code later would not be. W^X is not an issue for
    AOT code (it is in the read-only executable segment). For completeness: Android does allow apps to map
    executable memory at runtime (Chrome's and WebView's V8 JIT do), so "no JIT on Android" is a choice here, not
    a platform rule; iOS is the platform that forbids it for third-party apps [S3].
  - *What it gains.* Without runtime type feedback, AOT-compiled JS keeps every dynamic check: it is a baseline
    compiler run ahead of time, which removes dispatch and operand decoding and nothing else. The closest
    published number is Sparkplug: +41 % over Ignition on Speedometer [S2], +5-15 % on real-world browsing [S1].
    Profile-guided speculation (guess types from a recorded run, guard, fall back to the interpreter) can do
    better, but then we are writing an optimizing compiler with deopt, just offline. **Hypothesis: 1.3-1.5x on
    library code that matches, 0 on everything else.**
  - *Hit rate.* Speedometer's bundles are fixed files, so pinning by hash would hit 100 % there, which makes it
    a benchmark special-case unless it also hits on real sites. On real sites React and friends are bundled into
    per-site webpack/Vite chunks with per-site hashes; matching would have to be per function (hash of a
    function's normalized source), not per file. Unmeasured; I would expect low single-digit percent of real
    script bytes to match by file hash (hypothesis).
  - *Cost.* Months: a JS -> C compiler targeting QuickJS's object model and calling conventions, plus the
    matching machinery. APK size grows by the compiled libraries (megabytes per framework version).
  - *Risk.* High, and it drifts toward benchmark-specific work. Only worth it after 1.4/4 if a profile shows
    framework code dominates.

## 4. The runtime around the engine

- **GC.** QuickJS frees by reference counting with a cycle collector that runs when allocation crosses a
  threshold and walks the whole heap (`gc_decref`, `quickjs.c:7373`). No nursery: a short-lived object costs a
  malloc of the JSObject and another of its property array (`JS_NewObjectFromShape`, `quickjs.c:6136`), refcount
  traffic on every copy, and a free. V8's scavenger bump-allocates and frees a whole nursery at once; its parallel
  scavenger cut young-generation GC time 20-50 % [S8]. Measured: `alloc_small_objects` 2.9x behind Ignition and
  37x behind V8 warm (where escape analysis deletes the objects). The browser's own allocator is the page arena
  with size-class free lists (`src/c/arena.c:201`), not libc malloc as in this benchmark, so the browser's numbers
  will differ; measure there before acting. A generational tracing GC is a rewrite of QuickJS's memory model
  (PrimJS did it [S9]); **not a candidate**. Cheaper: allocate the property array inline with the object for
  small shapes (one allocation, not two). **Hypothesis: 1.3-1.6x on allocation-heavy rows, days of work.**
  Upside nobody else has: pages die whole, so the arena frees a page's heap in one step with no GC pass at all.
- **Pauses.** Refcounting frees incrementally, so QuickJS rarely has long pauses; the cycle collector is the
  exception, and its cost scales with heap size. This is a place an interpreter design can genuinely be smoother
  than V8 on a small heap. Not measured here.
- **DOM bindings.** Wrappers are created lazily per node and cached in `page->wrappers` (`src/c/js_dom.c:230-250`);
  attribute getters are C functions behind `JS_CGETSET` magic (`node_get`, `js_dom.c:607`). Each DOM property read
  from JS is a QuickJS property lookup that finds a getter, then a C call. Chrome's equivalent is generated
  bindings plus V8 fast API calls that JIT code can call directly. **Unmeasured, and it is the decisive
  unknown**: for jQuery and React-Redux (JS-bound on the host, PROGRESS.md:1244) we do not know the split between
  interpreter time and binding time. Experiment 1 below.
- **Microtask queue.** `JS_ExecutePendingJob` runs one job per call and allocates a job record per promise
  reaction. Not measured; only matters for promise-heavy frameworks (Lit, Vue's scheduler).
- **Strings.** QuickJS-ng v0.17 has ropes (`JS_TAG_STRING_ROPE`, `quickjs.h:185`) and atoms for property names.
  Measured: `+=` concatenation and join 1.5-1.6x behind Ignition, template literals 2.2x. Template literals
  compile to a chain of concatenations; a single "concat N parts" opcode that sizes the result once is an obvious
  fix. **Hypothesis: 1.5-2x on template_literal_html, days.**
- **Regex.** libregexp is a backtracking bytecode interpreter; V8 compiles regexes to machine code (irregexp).
  Half of jitless Speedometer 2.0's 40 % loss was the regex interpreter [S3]. Measured: regex replace with a
  callback 3.8x behind V8's own regex interpreter (`--jitless`) and 8.3x behind V8 default; it is also one of the
  few rows where QuickJS's *cold* time, compile included, is worse (2.4-3.1x). Fixes that are not a JIT: cache compiled regex bytecode per
  (pattern, flags) across `RegExp` objects, fast paths for literal and single-character-class patterns (a plain
  C scan), and making the replace-callback path not allocate per match. **Hypothesis: 2-3x on that row, a week.**
- **JSON.** 4.6x behind V8 jitless (both are runtime C/C++ with no JIT involvement): QuickJS's JSON.parse builds
  objects through the generic property-definition path. Fast path: build objects with a shape cache keyed by the
  key sequence, as V8 does. **Hypothesis: 2x, days.**

## 5. Where V8 loses, from its own publications

- **The JIT is worth less on Speedometer than on benchmarks of hot code.** TurboFan: 4.35x over Ignition on
  JetStream but 1.5x on Speedometer; Sparkplug: +45 % JetStream, +41 % Speedometer [S2]. All JIT tiers off:
  Speedometer 2.0 -40 %, Web Tooling -80 %, a real app (Living Room YouTube) only -6 % [S3].
- **Tiering and compile costs.** Maglev compiles 10x slower than Sparkplug and 10x faster than TurboFan [S2];
  Sparkplug cut V8 main-thread time (execution plus compilation) 5-15 % on browsing benchmarks [S1]. Every Speedometer iteration loads the workload into a fresh iframe
  (`benchmark-runner.mjs:501-510`), so (my inference, not measured) type feedback, which belongs to closures and
  closures are new in a new frame, starts over each iteration, while the bytecode can come from V8's isolate
  compilation cache [S5].
- **Memory.** V8 introduced Ignition first for Android devices with 512 MB of RAM or less (bytecode 25-50 % the
  size of baseline machine code, ~5 % less memory per tab) [S13]; lite mode (no feedback allocation, no
  optimizer) saved 22 % of a typical page's heap, up to 32 % [S4]; a feedback-free variant cost 120 % more V8 CPU
  time, which is why feedback is now allocated lazily after 1 KB of executed bytecode [S4]. Feedback vectors and
  compiled code are memory an interpreter never spends.
- **Low-end phones.** V8 measured lite mode on Android Go devices (1.8 MB less V8 heap) [S4]; the post does not say
  whether Chrome ships it on by default there. Where the optimizer is off for memory, the gap to an interpreter
  shrinks to the Ignition gap. The owner's phone is not such a device.
- **Energy.** Maglev lowered energy use 10 % on Speedometer [S2], i.e., energy follows time; there is no
  published case of an interpreter winning on energy per unit of work on hot code.

## 6. Measurements done for this report (safe, outside the tree)

All under `reports/js-engine/bench/`, QuickJS built privately in `/tmp/w-cbd18a-qjs-<cc>/` from
`vendor/quickjs-ng` (read only), logs in `reports/js-engine/logs/`:

- `run.sh micro 3` -> section 0 tables (`logs/101712-micro2.log`; the first run without the compile-inclusive column is `logs/101005-micro.log`).
- `run.sh compile 10` -> the compile/bytecode table (`logs/100947-compile.log`).
- `QJS_CC=/usr/bin/gcc run.sh qjs 1` alternating with the clang 22 and NDK clang 21 builds, 3 rounds each -> the
  compiler note (`logs/102242-gcc-vs-clang.log`, `logs/102545-ndk-clang-vs-clang22.log`). Note: `gcc` on PATH after
  `~/tools/env.sh` is a symlink to zig's clang; use `/usr/bin/gcc` for gcc.
- Not done: the phone (no device use; JOB-RULES), and the browser's own allocator (benchmarks use libc malloc).

## 7. Ranked experiments for this codebase

Ranked by expected gain per effort. Each starts with a red/green measurement, not a design.

1. **Split JS-bound time three ways on the slowest phone workloads** (React-Redux 5.52x, jQuery 3.76x,
   Stockcharts, Lit-CD 6.12x). Counters in the `-DBROWSER_TIMING` build around (a) `JS_CallInternal` entry from
   C, (b) every C binding (`js_dom.c` getters/setters/methods), (c) style and layout (existing). Success: for each
   workload, interpreter %, bindings %, style/layout % on the host, then on the phone through the owner. Decides
   whether 2/3 or binding work comes first. Days. Same owner run, almost free: a second APK with QuickJS built
   with PGO (instrumented build writes `.profraw` while the owner runs Speedometer; the NDK has the Android profile
   runtime, the host does not). Codegen is sensitive here (clang 22 vs gcc 14 = 1.45x, measured), so
   **hypothesis: 5-15 % from PGO**; success = >= 5 % on the phone geomean with the same build otherwise.
2. **Runtime-library fixes against the rows that lose to Ignition**, one at a time, each with its micro-benchmark
   from `bench/micro.js` as the red test: spread calls, closure creation, single-allocation small objects,
   template-literal concat, JSON.parse shape cache, regex literal/char-class fast paths. Success: each row within
   1.5x of `node --jitless` on the host; geomean QJS/jitless from 1.7 to <= 1.3; Octane and TodoMVC numbers from
   `tests/measure/js-speed/run.sh` not worse; test262 subset unchanged. These are patches to the vendored engine,
   recorded in `vendor/quickjs-ng/VENDORED.txt` as the existing patch is. Weeks.
3. **Inline caches for get_field/get_field2/put_field (+ call target cache)**, allocated lazily on second
   execution. Read quickjs-ng's 2024 IC and its removal first. Success: prop_* rows and Richards/DeltaBlue >= 1.3x
   faster than today's QuickJS (ahead of Ignition), React-Redux and jQuery host times >= 10 % lower, memory per
   page (arena high-water mark) within +10 %. 2-4 weeks.
   Delivery on Speedometer's fresh-iframe reloads (added m12): every suite runs in a new iframe, so caches that live
   in one realm start cold each time. The mechanism is a JS-level profile kept per script URL + content hash,
   structural only -- literal slot indexes, call targets by source position, no shape pointers -- that a new realm
   loads before running the script; a stale or missing profile means unspecialized ops, and every specialized op
   stays guarded. Measured there, not assumed.
4. **Per-URL bytecode cache on disk.** Success: second visit of a page with the CodeMirror/Nuxt bundles spends
   >= 10x less in script compile (measured 15-35x on the host); cache invalidated by engine build id; corrupted
   cache files rejected by checksum before `JS_ReadObject`. Days. Independent of Speedometer.
5. **Ceiling test for AOT before building it**: hand-translate the hottest 5 functions of one pinned library
   (by profile from 1) into C against QuickJS's API, call them in place of the bytecode, and measure that
   workload. Success criterion to continue: >= 1.3x on the workload. Below that, drop AOT. A week.

Not on the list, with the reason: register-bytecode rewrite and NaN-boxing (months for a hypothesized 5-25 %,
and our measured gap is not in dispatch); musttail dispatch (0-5 % published once compiler artifacts are removed);
a generational GC (rewrites QuickJS's memory model); writing a JIT (out of scope by the brief).

## Sources

- [S1] V8 blog, "Sparkplug — a non-optimizing JavaScript compiler", 2021-05-27. https://v8.dev/blog/sparkplug
- [S2] V8 blog, "Maglev - V8's Fastest Optimizing JIT", 2023-12-05. https://v8.dev/blog/maglev
- [S3] V8 blog, "JIT-less V8", 2019-03-13. https://v8.dev/blog/jitless
- [S4] V8 blog, "A lighter V8", 2019-09-12. https://v8.dev/blog/v8-lite
- [S5] V8 blog, "Code caching for JavaScript developers", 2019-04-08 (upd. 2020). https://v8.dev/blog/code-caching-for-devs
- [S6] PEP 659, "Specializing Adaptive Interpreter". https://peps.python.org/pep-0659/
- [S7] S. Brunthaler, "Inline Caching Meets Quickening", ECOOP 2010. https://www.unibw.de/ucsrl/pubs/ecoop10.pdf
- [S8] V8 blog, "Trash talk: the Orinoco garbage collector", 2019-01-03. https://v8.dev/blog/trash-talk
- [S9] PrimJS README (lynx-family). https://github.com/lynx-family/primjs
- [S10] Y. Shi, D. Gregg, A. Beatty, M. A. Ertl, "Virtual Machine Showdown: Stack Versus Registers", VEE 2005.
  https://usenix.org/legacy/events/vee05/full_papers/p153-yunhe.pdf
- [S11] N. Elhage, "Performance of the Python 3.14 tail-call interpreter", 2025. https://blog.nelhage.com/post/cpython-tail-call/
- [S12] "What's new in Python 3.14" (tail-calling interpreter). https://docs.python.org/3.14/whatsnew/3.14.html
- [S13] V8 blog, "Firing up the Ignition interpreter", 2016-08-23. https://v8.dev/blog/ignition-interpreter
- [S14] H. Xu, F. Kjolstad, "Deegen: A JIT-Capable VM Generator for Dynamic Languages", 2024. https://arxiv.org/abs/2411.11469
- [S15] quickjs-ng PR #609 "Rework inline cache handling", 2024-10-20. https://github.com/quickjs-ng/quickjs/pull/609
- [S16] T. Mikov, Static Hermes talks (React Native EU 2023, Chain React 2024).
  https://speakerdeck.com/tmikov2023/static-hermes-react-native-eu-2023-announcement
- [S17] Perry v0.5.17 release notes (Static Hermes comparison, single run by an interested party).
  https://newreleases.io/project/github/PerryTS/perry/release/v0.5.17
- [S18] Google Play policy, Device and Network Abuse. https://support.google.com/googleplay/android-developer/answer/9888379
