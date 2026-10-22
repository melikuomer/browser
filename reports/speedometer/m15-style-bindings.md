# m15: Lit-Complex-DOM style and jQuery bindings (queue item #62)

Host only. Every number is measured unless it says hypothesis. Base tree: d2757ed (#60), engine of #61.

## 0. Tools added for this item

- `tests/measure/profile/sample.sh` keeps one phase's samples: `BROWSER_SAMPLE_PHASE=js|binding|style|layout`
  (default js, as before). Addresses outside libbrowser.so are kept with the process's maps, so libc shows up by name
  (stripped libc: the nearest exported symbol, e.g. `memcpy@GLIBC?` stands for any of its internal mem* variants).
- Per-binding table (timing build): calls, self ms, inclusive ms for every registered C function QuickJS calls,
  written at exit to `$BROWSER_BINDING_OUT`, symbolized by `tests/measure/profile/bindings.py`. sample.sh writes it
  beside the samples (`<prefix>.bindings.txt`).
- Counters in the timing build: var() lookups, custom-property chain nodes those lookups walked, entries pushed
  (`customs:` line of phases.sh).

## 1. Profiles before any code

### A. TodoMVC-Lit-Complex-DOM, style phase

Sampler, style phase only, 3 iterations (logs/012159-c62-sample-lit-style.log, table
reports/speedometer/logs/c62-lit-style.txt): style was 78.6 % of engine time in that run (2244 ms in 33 runs).

| self % of style samples | function |
|---:|---|
| 51.8 | substitute (var() substitution; custom_lookup inlined into it) |
| 23.6 | outside libbrowser.so (libc; this run predates the maps copy) |
| 4.9 | style_subtree |
| 3.1 / 2.6 / 2.5 | match_from / part_matches / consider (selector matching) |

Inclusive: cascade_pass 63.4 %, substitute 54.6 %, selector matching (consider_bucket) ~11 %.

Counters, one iteration (logs/012442-c62-phases-lit-before.log): **66,938 var() lookups walked 74,070,998 chain
nodes** (1,107 per lookup on average); 22,946 custom-property entries pushed; style 704.8 ms in 15 runs, 73.7 % of
engine time.

Cause: the page's light DOM is a 13k-element Spectrum tree (`big-dom-with-stacking-context-scrollable.css`, 299 KB,
2,530 custom-property declarations, 2,323 distinct names, almost all on `.spectrum`). An element's custom properties
are a linked list (its own entries on top of its parent's chain), and var() resolves a name by walking that list
with a length check and memcmp. Below the `.spectrum` element every lookup walks past ~2,300 entries whose names
share the `--spectrum-` prefix. Not shadow-DOM selectors, not :host/::slotted, not invalidation breadth and not
adoptedStyleSheets re-parsing: those are together under the ~11 % selector-matching share.

### B. TodoMVC-jQuery, binding phase

Sampler, binding phase, 3 iterations (logs/012638-c62-sample-jquery-binding2.log, tables
reports/speedometer/logs/c62-jquery-binding.txt and .bindings.txt). Bindings 16.2 % of engine time (913.7 ms of
5628 ms; js 81.9 %).

| calls | self ms | % of binding self | self us/call | binding |
|---:|---:|---:|---:|---|
| 1,873 | 658.2 | 72.2 | 351 | node_set (innerHTML setter) |
| 2,500 | 162.5 | 17.8 | 65 | node_query_selector |
| 423,589 | 39.0 | 4.3 | 0.09 | node_get |
| 4,571 | 18.6 | 2.0 | 4.1 | document_get_element_by_id |

Inside the binding phase (samples, % of binding samples): document_set_inner_html 66 % inclusive, of which the
fragment parse 52 % (read_tag 18 % incl., buffer_append_input_byte 6.5 % self, in_body 9 %, html_tokenizer_init
4.1 % self: the byte-by-byte CR-normalising copy of the input) and the copy into the page (import_node 12 %);
libc mem* 17.8 % self, the biggest single caller being document_add_node's node-array growth (dom.c:148,
arena_resize -> memcpy, 5.4 %): the page's node array only grows (removed nodes are not reused), so each doubling
copies every node the page ever had. querySelector: js_dom_wrap and object creation for results.

The cost is not string conversion, atom lookup or layout flushes (native_box, the only flushing binding, 16 calls).
It is innerHTML: jQuery's TodoMVC re-renders the whole list through `.html()` on every change.

## 2. A: indexed custom-property chains (landed)

Change (src/c/style.c): each chain entry carries an FNV-1a hash of its name; once 32 entries (CUSTOM_INDEX_RUN) sit
above the previous index, the element's head gets an open-addressing index (nearest entry per name) covering it and
everything below, built from its own run plus the next index down. var() walks the entries above the nearest index
and probes it. Building costs at most one index per 32 entries pushed along any chain.

| measure | before | after | log |
|---|---:|---:|---|
| chain nodes walked by var() (one iteration, 66.9k lookups) | 74,070,998 | 716,342 | logs/012442-, 013622-c62-phases-lit-*.log |
| style phase, one iteration (timing build) | 704.8 ms | 355.1 ms | same |
| Lit-Complex-DOM workload, min / median (A/B, n = 15 processes x 5 kept iterations per side, A = d2757ed) | 445.6 / 456.7 ms | 263.2 / 267.7 ms | logs/013642-c62-ab-lit.log |

B/A: min 0.591, median 0.586. Gate (-10 %) met. Noise floor: A/A in section 4.

Guards: host suites every count identical to before apart from style 80 -> 84 (the new test,
test_custom_property_index: 100 names on an ancestor, an override and 40 more on the child, the nearest winning
through two indexes, a cousin's names invisible) [logs/014630-c62-host-tests-a.log]; wpt_fast "passed 98 failed 237
skipped 0 (regressions 0, improved 1)" both before and after; style suite under ASan+UBSan 84/0. Speedometer: 20/20
workloads "done true", no error [logs/014910-c62-speedometer-suites-a.log] (the script's exit status 1 is its own
trailing test; every workload line says done). Site benches (style.sh, 21 runs x 3 interleaved rounds against
d2757ed, logs/015028-c62-style-ab-a.log), style+layout medians base -> new: hackernews 2713-2741 -> 2707-2759 us
(noise), wikipedia 11609-12238 -> 11555-11664, kagi 4569-4902 -> 4391-4466, duckduckgo 2291-2435 -> 2118-2131,
google-search 44.7-49.2 -> 42.5-44.4. Page arena: duckduckgo +32.8 KB (340,688 -> 373,520 B: its sheets declare many
custom properties and now carry indexes), kagi and wikipedia +4 KB, others unchanged.

What is left in Lit's style time after this (hypothesis, not re-profiled; one fix per part): selector matching and the cascade itself
over 13k elements on each of the 4 full restyles ("rules/environment": a sheet added or the environment changed).

## 3. B: innerHTML (gate not met; changes kept, see decision)

The profile (section 1 B) points at innerHTML, so the fix family is innerHTML's own work, measured step by step
(A/B: A = d2757ed, B = the tree, which also has the Lit fix; that fix does not touch
jQuery: jQuery's style phase is 1.7 % and runs 504 var() lookups).

| step | change | jQuery B/A min | median | log |
|---|---|---:|---:|---|
| 1 | innerHTML parses straight into the page document (html_parse_fragment_into: the tree builder's "document node" is a detached holder; children spliced over as one list) instead of a fresh Document copied node by node | 0.982 | 0.976 | logs/021022-c62-ab-jquery-b1.log |
| 1+2 | read_tag appends name and value runs in one go (append_name_run, append_value_run) | 0.986 | 0.994 | logs/023446-c62-ab-jquery-b2.log (VM under load, see below) |
| 1+2+3 | html_tokenizer_init copies runs between CRs (memchr) instead of byte by byte | 0.983 | 0.967 | logs/025928-c62-ab-jquery-b3.log |

n = 15 processes x 5 kept iterations per side. From step 2 on, daily-learn's Gradle unit tests were running on the
same 2-core VM (load average 4); A and B alternate per process, so both sides share the load, but the spread is
wider. A/A under that same load right after (logs/025928-c62-ab-jquery-aa.log): jQuery min 0.995, median 1.004; Lit
min 1.032, median 0.988. So jQuery's -1.7 % (min) / -3.3 % (median) is outside the floor, and short of the -5 % gate.

Why it stops short (measured, then my reading): innerHTML's input is large (612 sets, 8.47 MB in one iteration, 13.8
KB per set: the whole list re-rendered on every change) and was ~12.7 % of engine time; the re-profile after step 2
(logs/025528-c62-sample-jquery-binding-b2.log) puts most of what is left in the page's append-only storage growing:
the node array (dom.c document_add_node -> arena_resize, 7.3 % of binding samples), the wrapper array that follows
node_capacity (js_dom_wrap, 3.0 %) and the string pool (2.7 %). Removed nodes are never reused, so every re-render
adds ~14 KB of nodes and strings for good, and every doubling copies all of it. Reusing removed nodes needs to know
that no wrapper (or descendant's wrapper) still names them, which is a lifetime redesign (wrappers, GC), not a
binding fix. The rest of the binding time is querySelector (17-23 %) and the JS-side object creation for wrappers.
JS itself is 80-84 % of jQuery's engine time; no binding change can move the workload more than its share.

Decision (mine): stop B at the gate, as the brief says, but keep the three steps. They are outside the A/A floor in
the right direction, every suite count is unchanged, and they also make whole-page parsing faster (below). They are
one commit, separate from A, so `git revert` takes them out alone if the owner wants the gate read strictly.

Side effect, measured (tests/measure/parse.sh, 21 runs, rounds 1-3 interleaved with d2757ed under the same load,
logs/034019-c62-style-parse-ab-b.log), html_parse medians base -> new: wikipedia 8216-9747 -> 4988-5174 us, github
11542-12152 -> 5509-5876, google-home 2253-2395 -> 1677-1781, google-search 336-340 -> 153, hackernews 821-836 ->
509-514. Steps 2 and 3 are the tokenizer's; step 1 does not touch html_parse.

Guards: host suites every count identical, plus html_tree 64 -> 69 (test_inner_html_in_place: result in place and
nothing on the Document node, a row context, a 256 KB parse moving the string pool while a custom element's name is
the context, a too-deep result refused with the parent kept; it passes on the old code too, it guards behaviour) and
html_tokenizer 63 -> 64 (cr_at_ends_and_doubled); html5lib tokenizer 6976 passed 60 skipped, tree 1765 passed 27
skipped, wpt_fast "passed 98 failed 237 skipped 0 (regressions 0, improved 1)" [logs/025713-c62-host-tests-b3.log];
html_tree and html_tokenizer suites under ASan+UBSan 69/0 and 64/0. Speedometer 20/20 done, no error
[logs/033848-c62-speedometer-suites-b.log]. Style+layout: wikipedia/hackernews/kagi against the A commit, 5
interleaved rounds under load (logs/034834-c62-style-ab-b-wiki.log): wikipedia medians 12093-12783 (A) vs
12353-12857 us (new), hackernews 2889-3140 vs 2859-2960, kagi 4649-5004 vs 4788-5361: overlapping ranges, within
this load's noise. The first 3-round run (logs/034019-) had wikipedia +10 % in two rounds and equal in the third;
the 5-round rerun does not reproduce it.

## 4. Noise floor

A/A, both sides the final tree, n = 15 x 5 per side, under the daily-learn load (logs/025928-c62-ab-jquery-aa.log):
jQuery min 0.995 median 1.004; Lit min 1.032 median 0.988. Earlier quiet-VM A/A (#61): mins +-0.5 %, medians +-1.5 %.
Lit's measured change (0.59) is far outside either; jQuery's (0.983 / 0.967) is outside the jQuery floor.
