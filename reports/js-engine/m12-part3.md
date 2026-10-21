# m12 part 3: inline caches, gate 1 (queue item #60) -- stopped at the gate

Section 7 item 3 of faster-than-jit.md, on the master 270b8c974a engine (#61). Host only. Every number below is
measured unless it says hypothesis.

## 1. What upstream did, and why it was removed (read before writing code)

From the quickjs-ng history (clone of upstream, `git log --grep`) and the GitHub issues/PRs fetched 2026-10-22:
- #120 (2023-11-29, v0.2.0) "Add Poly IC", condensed from openwebf/quickjs: polymorphic inline caches for property
  get/set, allocated per function at compile time. Its own Octane table: DeltaBlue +10 %, Box2D +19 %, Gameboy +10 %,
  RayTrace +4.5 %, NavierStokes +2 %, Octane score +2.4 %.
- #334 "Don't serialize IC opcodes", then #609 (2024-10-20) "Rework inline cache handling": smaller JSInlineCache
  ("one is allocated per function so it adds up"), suspected bugs in the original exposed, and the stated plan for
  lazy and "second-chance" allocation (allocate on second use, "a lot of code (maybe even most) only runs once, ergo,
  any work to set up ICs is actually a deoptimization"). microbench.js 34 s -> 32 s.
- Issue #876 (an embedder: quickjs-ng 3 % more instructions and 2 % more peak memory than Bellard's) led to #884
  "Remove inline caches" (2025-02-06, Ben Noordhuis): "benchmarks show it's currently a mixed bag: sometimes
  faster, sometimes slower, always more memory hungry". His web-tooling-benchmark table, IC vs no IC: mean 1.037,
  prettier 1.54 and babel-minify 1.42 faster, but typescript 0.89, babel 0.94, babylon 0.94, prepack 0.94 slower.
  An arm64 vs x86 difference was raised in the thread and not settled.

Reading (mine): the upstream ICs paid per function whether or not code ran twice, and their gains were concentrated
in a few property-heavy programs. Gate 1 below therefore tried the cheapest form: monomorphic, lazily allocated on a
site's second run, own property or direct prototype only, guarded by a shape identity.

## 2. Gate 1 prototype (reverted)

Patch: reports/js-engine/patches/c60-field-cache-gate1.diff (against quickjs.c 899569b0 and quickjs-opcode.h of #61).
- Two opcodes get_field_ic / get_field2_ic. With the short opcodes the 8-bit opcode space had 4 values left, so a
  separate "warm" opcode pair (4 opcodes) did not fit. A site's second run is detected with a bit per bytecode byte
  (allocated on the function's first property read), and only then does it get a slot and rewrite its opcode.
- JSShape.id: a 32-bit identity, new on creation and on every in-place change (add_shape_property,
  js_shape_prepare_update, compact_properties), so a cache can never match a different layout at a reused address.
  Holding shape references instead was ruled out by #56's measurement: a second reference turns QuickJS's in-place
  shape growth into clones.
- Slot: atom, receiver shape id, holder shape id (direct prototype hits), property index. On a miss the slot
  refills (up to 16 times, then the site only walks), else the interpreter's own inline walk runs.
- Not serialized: JS_WriteFunctionBytecode writes the plain opcode and atom back.

Host suites with the prototype: every count identical (logs/005627-c60-host-tests-ic.log).

### Measured

Workloads (tests/measure/js-speed/workload_ab.sh, n = 15 per side, A = the #61 tree):

| version | React-Redux B/A min | median | Stockcharts B/A min | median | log |
|---|---:|---:|---:|---:|---|
| v1: miss path = generic JS_GetPropertyInternal | 1.011 | 1.020 | 1.007 | 1.002 | logs/010240-c60-ab-gate1.log |
| v2: miss path = inline walk, refills capped at 16 | 1.002 | 1.011 | 1.010 | 1.002 | logs/011316-c60-ab-gate1-v2.log |

Gate: a median improvement of at least 3 % on React-Redux or Stockcharts. Neither version improves either workload.
Both are within the noise floor (mins +-0.5 %, medians +-1.5 %) or slightly slower.

Micro rows, min warm us per op, B/A against the #61 tree (logs/*-c60-micro-base.log, logs/011137-c60-micro-ic2.log;
this VM's micro noise is several %): prop_monomorphic 0.929, prop_polymorphic4 1.104, prop_megamorphic 1.175,
proto_chain_method 1.008, array_push_index 0.853, dom_graph_walk 0.933, vdom_keyed_diff 1.058; geomean 1.001.
Octane under QuickJS, v2 (logs/011820-c60-js-speed-ic.log vs logs/003222-c61-js-speed-after.log): Richards 8.647 ->
8.191 ms (-5.3 %), DeltaBlue 15.652 -> 16.648 (+6.4 %), Splay 5.120 -> 5.246, RayTrace 98.079 -> 99.784, TodoMVC-ES5
1072.1 -> 1073.0.

### Why it does not pay here (reading, partly measured)

- What a hit saves is find_own_property's hash walk at one level. The m12-part2 profile puts all of OP_get_field at
  8.6 % / 4.9 % of JS samples. Only part of that is the walk, and the rest (the dispatch, the value's refcount, the
  object's cache line) stays. The ceiling was a few percent on React-Redux even with every site monomorphic.
  Hypothesis, consistent with the measurement.
- Sites that are not monomorphic pay more than before: the identity compare, a slot load, and refills
  (prop_polymorphic4 +10 %, prop_megamorphic +17 %, DeltaBlue +6 %). React and Redux code is dominated by generic
  helpers (shallowEqual, reducers, props spreading) that see many shapes per site.
- This matches upstream's experience in #884: wins on a few programs, losses on others.

## 3. Decision

Stopped at gate 1 as the brief asks: no engine change kept, vendor/quickjs-ng byte-identical to #61. Items 3's later
steps (put_field, call-target cache) were not started. My recommendation: the remaining interpreter share (dispatch
and frame setup, 16-19 % of JS samples) and compile time (5.5 % on Stockcharts, section 7 item 4, the bytecode cache)
are the next measurable levers. A polymorphic IC is not one, by this data and upstream's.
