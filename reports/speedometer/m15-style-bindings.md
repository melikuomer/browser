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

What is left in Lit's style time after this (not chased: one fix per part): selector matching and the cascade itself
over 13k elements on each of the 4 full restyles ("rules/environment": a sheet added or the environment changed).
