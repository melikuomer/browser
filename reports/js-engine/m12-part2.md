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

### Attempt 1: shape transition cache (reverted)

Each shape kept a reference to the shape its last one-property extension led to (chains up to 16 properties), so
object literals rebuilt after their previous objects died would find their chain with one compare instead of the
shape hash, and the chain would stay alive while its root does. Patch kept as
reports/js-engine/patches/c56-shape-transition-cache.diff (against quickjs.c 14dd03a9).

- Micro (reports/js-engine/bench/micro_ab.sh, min of 5 alternating runs, logs/231425-c56-micro-transition.log):
  object_for_in_copy 0.953, object_literal_wide 0.977, object_spread_babel 0.992, alloc_small_objects 0.989,
  prop_megamorphic 1.006 (B/A of warm us per op). The micro A/A on this shared 2-core VM moved one row by 29 %
  (object_spread_babel, GC-bound), so rows under ~5 % are not evidence either way.
- Workloads (n = 15 per side, logs/231927-c56-ab-transition.log): Stockcharts B/A min 1.006, median 0.998;
  React-Redux min 0.998, median 0.992. Within the A/A noise floor.
- Why, counted in a scratch build (BROWSER_SHAPE_STATS, one iteration): Stockcharts made 1.04M cache hits and 252k
  hash hits, but also 492k shape clones and 264k in-place additions; React-Redux 387k hits, 309k clones. A cached
  child carries a second reference, so the next property that is new for it clones the shape where QuickJS used to
  grow it in place. The saved hash lookups paid for the extra clones and nothing was left.

### Attempt 2: a spare arena per size class (reverted)

QuickJS-ng releases each 4 KB small-block arena the moment its last block is freed; a class whose live block count
hovers at an arena boundary maps, initializes and releases arenas repeatedly. Keeping one empty arena per class
(31 x 4 KB at most per runtime): Stockcharts B/A min 0.999, median 1.012; React-Redux min 0.995, median 0.962 (A's
own spread; n = 15 per side, logs/232930-c56-ab-spare-arena.log). Within noise. Patch kept as
reports/js-engine/patches/c56-spare-arena.diff.

### Where this leaves item 2 (stopping, per the brief's rule)

The brief stops when the next item is more than two days for under 3 % on these workloads. Two cheap, targeted
changes at the two biggest runtime-library areas measured at zero within a noise floor of about 0.5 % (mins). What is
left in those areas is a redesign, not a fix:
- property addition (7.5 % / 10.6 % self): the cost is spread over hash walks, clones, in-place growth and property
  array reallocs for objects whose key sets differ (37 % of additions on Stockcharts found no existing shape). A
  transition tree with slack tracking in V8's manner is days of work in shape lifetime code, for a part of a 10 %
  area: under 3 % expected (hypothesis).
- atoms (5.8 % / 6.8 %): string keys that are not atoms (hasOwnProperty(key) is 1.2 % of Stockcharts' JS alone) are
  hashed and looked up on every use. Internalizing strings in place needs a forwarding representation for JSString:
  days, a few % at most (hypothesis).
- allocator (5.8 % / 8.5 %): the remaining self time is misses on the free block's header (quickjs.c js_arena_malloc
  `ar->first_free_block = b->u.free_next`), which a different free-list layout would not remove.

The profile says where the larger shares are: the interpreter's own dispatch and frame setup (16-19 % of JS samples
on lines without source, the computed-goto jumps and call entry) and property reads in the interpreter (OP_get_field
8.6 % on React-Redux, 4.9 % on Stockcharts, plus get_field2/put_field). Those are section 7 item 3 (inline caches)
and the call path, not runtime-library fixes. My recommendation: item 3 next, with its success criterion as written,
starting from the find_own_property share measured here.

Host state at the end of #56 (no engine change landed): Speedometer 20/20 workloads finish on the host
(tests/measure/speedometer-suites.sh, -O1 -g test library, logs/233510-c56-speedometer-suites.log); per-workload
before/after is the A/A table above, since before = after. test262 subset not re-run: quickjs.c is byte-identical to
the start of the item (sha256 14dd03a9...).
