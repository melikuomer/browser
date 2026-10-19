# JavaScript speed, QuickJS-ng vs V8 (milestone 8, phase 2)

Measured 2026-10-19 20:28-20:40 (+03) on this VM: x86_64, 2 cores, load average 0.3 at start, gcc 14 -O2 for
QuickJS-ng v0.17 (same flags as the APK's C), node v24.22.0. Tool: `tests/measure/js-speed/run.sh 5` (byte-identical
source under both engines, rounds alternating; each round = median of 7 samples, each sample >= 50 ms of runs).
Logs: `logs/202837-measure-js-speed.log` (QuickJS vs V8, n=5 rounds), `logs/*-measure-js-speed-split.log`
(DOMParser share, n=5), `logs/*-measure-js-speed-jitless.log` (V8 with `--jitless`, n=5).
**Host numbers, not the phone.** The phone (Cortex-A7xx class) will differ in absolute terms; the ratio between
an interpreter and a JIT is expected to be similar (hypothesis, not measured on ARM).

## Results (ms per run, median of 5 rounds, min-max)

| benchmark | QuickJS-ng | V8 (node, JIT) | QuickJS / V8 | V8 --jitless | QuickJS / jitless |
|---|---:|---:|---:|---:|---:|
| TodoMVC-ES5, 3 steps, fake DOM | 1099 (1088-1130) | 136.8 (134.9-142.6) | 8.0 | 391.9 (390.0-393.7) | 2.8 |
| Richards | 8.76 (8.68-8.91) | 0.198 (0.197-0.200) | 44.3 | 5.02 | 1.7 |
| DeltaBlue | 16.27 (16.11-16.46) | 0.205 (0.181-0.326) | 79.5 | 9.38 | 1.7 |
| NavierStokes | 161.6 (159.6-162.9) | 5.98 (5.96-6.05) | 27.0 | 194.1 | 0.8 |
| Splay | 5.39 (5.08-5.49) | 1.09 (0.78-1.17) | 4.9 | 4.73 | 1.1 |
| RayTrace | 98.1 (98.0-99.7) | 3.05 (2.75-12.22) | 32.2 | 44.7 | 2.2 |
| geomean | | | **22.3** | | 1.5 |

The TodoMVC row runs the workload's own helpers/store/model/template/view/controller files against
`tests/measure/js-speed/fake_dom.js` (a DOM written in JS) through the three steps in `tests.mjs`. In that bench
the fake `DOMParser` (regex HTML parsing in JS) is 590 of 1090 ms under QuickJS and 69 of 146 ms under V8
(split log); without it the ratio is about 500 / 77 = **6.4x**. In the browser that parse is C (the HTML
tokenizer and tree builder), so it is not JS time there.

Reading: QuickJS is within 0.8-2.8x of V8's own interpreter (Ignition, `--jitless`). The 5-80x gap to V8 is the
JIT tiers (Sparkplug/Maglev/TurboFan) and inline caches feeding them, not a slow interpreter. Object-heavy,
call-heavy code (Richards, DeltaBlue: property access and virtual calls) is where a JIT wins most; string- and
allocation-heavy code (Splay, the TodoMVC templates) least.

## What share of Chrome's time is JavaScript (estimate, no DevTools data)

Chrome's per-iteration means on the phone (baseline file) include JS, DOM work in C++, style, layout and, for
the async half, paint. Reasoning from the workload code, not measured:

- **TodoMVC-ES5 (49.2 ms):** each of the 100 adds re-renders the whole list through `DOMParser.parseFromString`
  + `replaceChildren` (about 5,050 `<li>` subtrees parsed over the step, ~25,000 elements). That is parser and
  node-creation work in C++; JS is the template string replaces, JSON round trips of the store and the event
  dispatch glue. Estimate: JS 20-35 % of the time.
- **Framework TodoMVCs (React, Vue, Angular, Preact, Svelte, Lit, Backbone, jQuery; 12.8-125 ms):** virtual-DOM
  diffing, reactivity and template code is JS; each step ends in a style + layout of a few hundred elements
  (Complex-DOM variants: ~6,000 more static elements, which makes style/layout heavier). Estimate: JS 40-60 %.
- **NewsSite, Editors, Charts, Perf-Dashboard (27-96 ms):** framework JS plus heavier layout (news), text
  measurement and selection (editors), SVG/canvas geometry (charts). Estimate: JS 40-60 %.

With QuickJS at ~6-80x V8 (TodoMVC-shaped code nearer the low end), the JS part alone of a workload whose JS
share is 40 % would take 0.4 x 49 ms x 6..22 = 120-430 ms on the phone, against Chrome's whole 49 ms.

## Verdict

See NOTES.md "Milestone 8 verdict".
