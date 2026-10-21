# m12 part 2: where QuickJS spends React-Redux and Stockcharts time (queue item #56)

Section 7 item 2 of faster-than-jit.md (runtime-library fixes), driven by m12-split.md: React-Redux spends 96.9 % and
React-Stockcharts-SVG 98.0 % of engine time inside QuickJS. Host only; every number below is measured unless it says
hypothesis.

## 1. Profile (host, sampled)

This VM has no perf (not installed, perf_event_paranoid 3, no root), and a SIGPROF profiler does not survive inside
the JVM. tests/measure/profile/sampler.c is linked into the profile build of libbrowser.so (sample.sh: gcc -O2
-fno-omit-frame-pointer, -DBROWSER_TIMING): a CLOCK_MONOTONIC timer sends SIGRTMIN+5 to the JS thread every 250 us;
a sample is kept only while timing.c's phase is JS (so the profile is exactly the "js" share of the m12 split), with
the PC and up to 6 frame-pointer return addresses. sample.py symbolizes with the NDK's llvm-symbolizer (inlined
frames kept: a PC in JS_CallInternal maps to the CASE(OP_...) above its call-site line). A thread-CPU-time timer was
tried first and gave one sample per ~10 ms (CPU-time timers are checked at scheduler ticks), hence wall time.

Runs: 3 iterations of each suite under SiteProbe and the real Speedometer 3.1 runner.
- React-Redux: 11982 samples = 3.0 s of JS (230149-sample-TodoMVC-React-Redux.{samples,txt}).
- Stockcharts: 16930 samples = 4.2 s of JS (230239-sample-React-Stockcharts-SVG.{samples,txt}).

### Self time by area (tests/measure/profile/categories.py, first matching rule wins)

| area | React-Redux | Stockcharts |
|---|---:|---:|
| interpreter (JS_CallInternal itself) | 54.0 % | 42.0 % |
| property add / shapes (add_property, add_shape_property, resize_properties, JS_CreateProperty, JS_DefineProperty, JS_NewObjectFromShape, clone/free shape) | 7.5 % | 10.6 % |
| property get/set in the runtime (JS_GetPropertyInternal, JS_SetPropertyInternal2, GetOwnProperty*, Object.keys, hasOwnProperty) | 7.2 % | 6.7 % |
| allocator (js_arena_malloc/free/realloc, arena_new, js_free_rt) | 5.8 % | 8.5 % |
| atoms (string key -> atom: __JS_NewAtom, __JS_FindAtom, JS_ValueToAtomInternal, __JS_AtomToValue) | 5.8 % | 6.8 % |
| parser / compiler | 2.6 % | 5.5 % |
| equality (js_strict_eq_slow, js_eq_slow) | 2.9 % | 2.2 % |
| calls (js_call_c_function, bound functions, Function.prototype.call/apply, closures, Array.prototype.every) | 2.3 % | 3.0 % |
| gc / free of objects | 1.5 % | 2.0 % |
| strings | 1.0 % | 2.0 % |
| timing hooks of the profile build itself | 2.0 % | 1.6 % |
| outside libbrowser.so (libc) | 4.5 % | 4.4 % |

### Inside the interpreter (JS_CallInternal self time, by opcode, % of all JS samples)

| opcode | React-Redux | Stockcharts |
|---|---:|---:|
| no line / function entry and exit (dispatch jumps, frame setup) | 19.4 % | 16.1 % |
| OP_get_field (find_own_property inlined: hash walk, clz64, hash_atom) | 8.6 % | 4.9 % |
| OP_put_field | 2.7 % | 1.5 % |
| OP_tail_call, OP_tail_call_method | 3.1 % | 3.6 % |
| OP_get_field2 | 1.8 % | 2.0 % |

Inclusive (a function anywhere in the sampled 7 frames): js_call_bound_function 31 % / 10 %, js_array_every
15 % / 20 % (React's shallow comparisons; mostly the callbacks it calls), add_property 7.8 % / 11.2 %.

### Reading (mine)

- The largest single runtime-library area on both workloads is **adding properties** (object literals, spread /
  Object.assign / defineProperty in transpiled code): 7.5 % and 10.6 %. Line level: find_hashed_shape_prop's hash
  chain walk (cache misses on the candidate shapes), add_shape_property's atom dup and hash link, resize_properties'
  realloc, JS_NewObjectFromShape's usable-size bookkeeping.
- The **allocator** is next on Stockcharts (8.5 %): js_arena_malloc's misses on the free block's header
  (quickjs.c:1842) and arena_new: QuickJS-ng's small-block arenas are 4 KB and released the moment their last block is
  freed, so a size class that oscillates around an arena boundary maps, initializes and frees arenas repeatedly.
- **get_field** (8.6 % / 4.9 %) is the inline-cache item (section 7 item 3), not this one.
- Parsing (5.5 % on Stockcharts) is the bytecode-cache item (section 7 item 4).

## 2. Fixes, one at a time

A/B harness: tests/measure/js-speed/workload_ab.sh builds two -O2 libbrowser.so (no timing hooks), one from a saved
quickjs.c (A) and one from the tree (B), and runs them alternately under SiteProbe; each process runs 6 iterations and
drops the first. Summary by workload_ab.py (min and median of the rest).

Noise floor, A/A (both sides the same quickjs.c, 2 rounds, n = 10 per side, logs/230452-c56-ab-aa.log): React-Redux
B/A min 0.995, median 1.015; Stockcharts min 1.003, median 0.999. A change under about 1.5 % on medians (0.5 % on
mins) is not distinguishable here.
