# Speedometer 3.1 gap report (milestone 8, phase 1)

Written 2026-10-19 20:30 (+03) by queue item #38. Nothing here is implemented yet.

## What was run

- **Mirror:** `scripts/fetch-speedometer.sh` -> `tests/fixtures/speedometer/` (not committed: 343 files,
  30.6 MB; the script is pinned). Source WebKit/Speedometer branch `release/3.1`, commit
  `1386415be8fef2f6b6bbdbe1828872471c5d802a` (2025-03-11), mirrored 2026-10-19T17:19:38Z. Only the runner and
  the 20 default-suite workloads (the ones in `chrome-baseline-2026-10-18.json`). Manifest:
  `reports/speedometer/mirror-manifest.txt`.
- **Loader:** `python3 -m http.server 8031 --bind 127.0.0.1` in the mirror. Not a file:// loader: the
  shell's `Page.load` only speaks http(s), and a loopback server exercises the same request path the phone
  uses. Decision recorded here; a file:// loader can come later if loopback ever matters.
- **Host harness:** `tests/SiteProbe.java` over the JNI library (`out/host/libbrowser.so`, real parse, prelude,
  scripts in order, DOMContentLoaded/load, 120 frames of timers). Run on the runner page and each workload as a
  top-level page: `logs/202103-speedometer-probe-workloads.log`, `logs/202207-speedometer-probe-workloads-xss.log`.
- **Static scan:** `scripts/speedometer-scan.py` counts API names per workload bundle
  (`logs/*-speedometer-scan.log`). A count means the bundle *names* the API, not that the measured path calls it.

## Order the runner hits things

Each step blocks everything after it. Observed means the probe showed it; read means I read it in the
runner source (`resources/benchmark-runner.mjs`, `main.mjs`) and the browser source, not run.

1. **Module scripts** (observed). `index.html` has exactly one script: `<script type="module"
   src="resources/main.mjs">`, which statically imports `benchmark-runner.mjs`, `tests.mjs`, `params.mjs`,
   `metric.mjs`, ... The browser skips module scripts on purpose (`src/c/dom.c:336`), so the probe shows the
   runner page with no script run and no error. Nothing else matters until this lands. QuickJS-ng has
   modules (`JS_EVAL_TYPE_MODULE`, a module loader hook); the work is the loader over the shell's fetch,
   deferred-by-default ordering, and `import()` returning a promise the page's job loop settles.
   Also needed by 8 workloads directly (WebComponents, Angular-CD, Lit-CD, News-Nuxt, CodeMirror, TipTap,
   Plot, Chartjs).
2. **Runner UI** (read). The owner taps "Start Test": `<button>` click handler, `location.hash`
   sections, `URLSearchParams`, `getBoundingClientRect` of `<main>`. These exist today. `navigator.wakeLock`
   absent is handled by the runner.
3. **`<iframe>` with a same-origin nested document** (read; absent: no `contentDocument`/`contentWindow`
   anywhere in `src/`). `_appendFrame` creates an iframe styled 800x600 absolute; `_prepareSuite` sets
   `frame.onload` then `frame.src = "resources/<workload>"`. The runner then reaches synchronously into the frame:
   `frame.contentDocument.querySelector(...)`, `frame.contentWindow[fn]()`, `node.ownerDocument.defaultView`,
   `new contentWindow.MouseEvent(...)`, `contentDocument.body.getBoundingClientRect()` (forced layout of the
   frame, counted in the score). Requires: a second document + window global (realm) per frame navigation,
   inside the parent page, sharing objects both ways; the iframe element's `load` event / `onload`; the frame
   laid out at its own 800x600 viewport. 21 navigations per iteration (warmup + 20), 10 iterations.
   **Every workload needs this.** Lifetime question to settle in design: the frame document lives shorter than
   the page (one per suite) but its JS objects live in the page's runtime (one QuickJS runtime per page, the
   arena is its allocator), so a frame cannot simply get its own arena; options are a frame arena for the DOM
   only, or accepting page-arena growth across 210 frame loads (measure both).
4. **Warmup suite page methods** (read): `HTMLElement.click()` (absent: no `click` in `js_dom.c` or the
   prelude), `focus()` (present), `value` setter (present), `new Event` (present, m7.3), `new KeyboardEvent`,
   `new MouseEvent`, `new WheelEvent` (absent), `document.createEvent("Event").initEvent` (present).
   `KeyboardEvent` init must carry `keyCode`/`which`/`key`: every TodoMVC "enter" goes through it.
5. **Scheduling** (read): `requestAnimationFrame` (present, prelude), `setTimeout(0)` (present),
   `performance.now` (present), `performance.mark/measure` (present as no-ops; the runner only uses the
   returned numbers from `performance.now`, so no-ops do not change the score). Default `measurementMethod`
   is `raf`: sync step in one rAF callback, async step after a second rAF + `setTimeout(0)`. Shell frame
   pacing on the phone therefore shows up in the async time.
6. **`page.layout()`** (read, 18 call sites in `tests.mjs`): `document.elementFromPoint` on the runner
   document (absent).
7. **Per-workload code** (table below).

## Per workload

Probe column: what the workload printed when loaded as a top-level page (before any runner step ran; module
workloads print nothing because their scripts are skipped). Chrome column: mean ms per iteration from the
baseline.

| workload | Chrome ms | probe at load | also needs (scan + steps) |
|---|---:|---|---|
| TodoMVC-JavaScript-ES5 | 49.16 | `NodeList` global, `DOMParser` | KeyboardEvent (enter), click |
| TodoMVC-JavaScript-ES6-Webpack-Complex-DOM | 40.69 | `NodeList` global | KeyboardEvent, click; 700 KB complex-DOM HTML |
| TodoMVC-WebComponents | 22.78 | silent (modules) | customElements, attachShadow, adoptedStyleSheets/CSSStyleSheet.replaceSync, `<template>`, shadow-aware querySelector path |
| TodoMVC-React-Complex-DOM | 38.16 | `document.defaultView` undefined (router, app.bundle.js 2:132164) | MessageChannel (React scheduler), createElementNS |
| TodoMVC-React-Redux | 41.07 | `attachEvent` called: React picks its IE path because `'oninput' in document` is false (app.bundle.js 2:38230) | on* event-handler properties, MessageChannel |
| TodoMVC-Backbone | 30.08 | `'document' of undefined` (router falls back to an iframe because `'onhashchange' in window` is false) | getComputedStyle, createComment |
| TodoMVC-Angular-Complex-DOM | 35.36 | silent (modules) | zone.js patches, createComment, TreeWalker, MutationObserver |
| TodoMVC-Vue | 24.80 | `SVGElement` global | createComment, `<template>`, Proxy (QuickJS has it) |
| TodoMVC-jQuery | 125.41 | `'document' of undefined` in director.min.js 7:2885 (same onhashchange fallback) | createComment |
| TodoMVC-Preact-Complex-DOM | 14.82 | no error | runner only (unverified until steps run) |
| TodoMVC-Svelte-Complex-DOM | 12.77 | no error | runner only (unverified until steps run) |
| TodoMVC-Lit-Complex-DOM | 18.37 | silent (modules) | customElements, shadow DOM, adoptedStyleSheets, TreeWalker, createComment, `<template>` |
| NewsSite-Next | 82.78 | **JVM SIGSEGV** with the default 1 MB Java thread stack; no error with `-Xss64m` (see below) | MessageChannel, createElementNS, pushState |
| NewsSite-Nuxt | 92.51 | silent (modules) | Proxy, `<template>`, createComment, pushState |
| Editor-CodeMirror | 26.97 | silent (modules) | contenteditable editing, getSelection/Range, Range.getClientRects, caretRangeFromPoint, elementFromPoint, MutationObserver, ResizeObserver, IntersectionObserver, KeyboardEvent/MouseEvent, getBoundingClientRect (41 sites), adoptedStyleSheets |
| Editor-TipTap | 85.84 | silent (modules) | contenteditable, getSelection/Range, getClientRects, elementFromPoint, MutationObserver |
| Charts-observable-plot | 61.08 | silent (modules) | SVG elements via createElementNS (6), devicePixelRatio |
| Charts-chartjs | 58.92 | silent (modules) | canvas 2D (34 getContext, 13 measureText), ResizeObserver, MutationObserver |
| React-Stockcharts-SVG | 96.16 | no error at load | SVG createElementNS, getBBox, canvas getContext/measureText, MessageChannel, getBoundingClientRect |
| Perf-Dashboard | 56.83 | `alert` undefined: its feature check `Element.prototype.attachShadow` fails first | customElements, shadow DOM, postMessage, canvas |

## Gap list with size estimates

Sizes are my estimates in working days for this codebase, not measured; "unlocks" counts workloads for
which this is on the critical path (after modules + iframe, which gate all 20).

| # | piece | unlocks | estimate |
|---|---|---|---|
| G1 | module scripts: static imports, module map per page, `import()`, deferred order | runner + 8 | 1.5 d |
| G2 | iframe: nested document + window realm, contentDocument/contentWindow, defaultView, load event, frame layout at its viewport, lifetime of the frame's DOM | all 20 | 3 d |
| G3 | `click()`, KeyboardEvent/MouseEvent/WheelEvent/InputEvent constructors with init dicts, `elementFromPoint` | all 20 | 0.5 d |
| G4 | small globals: `NodeList`/`HTMLCollection`/`SVGElement`... constructors as globals, `document.defaultView`, on* handler properties (`oninput`, `onhashchange`, ...), `alert` no-op, `DOMParser` (HTML) | ES5, ES6-CD, React x2, Backbone, jQuery, Vue, PerfDash | 1 d |
| G5 | MessageChannel/MessagePort + `window.postMessage` (same-window, async task) | React x2, News-Next, Stockcharts, PerfDash | 0.5 d |
| G6 | Comment nodes (`createComment`, nodeType 8, parsed comments kept) | Vue, Angular, Lit, Nuxt, Backbone, jQuery | 1 d |
| G7 | `<template>` content fragment, TreeWalker/NodeIterator | Lit, WebComponents, Angular, Vue, Nuxt | 1 d |
| G8 | custom elements (define, upgrade, connected/disconnected/attributeChanged callbacks) | WebComponents, Lit, PerfDash | 2 d |
| G9 | shadow DOM (attachShadow, shadowRoot, scoped querySelector, style scoping, slots) + adoptedStyleSheets/CSSStyleSheet | WebComponents, Lit, PerfDash | 4 d |
| G10 | SVG elements in the namespace (createElementNS, attributes, getBBox), drawn or at least laid out as boxes | Vue (global), Plot, Stockcharts, React (namespace only) | 2 d (no drawing) / 5 d (drawn) |
| G11 | canvas 2D (context API to a display-list or bitmap, measureText) | Chartjs, Stockcharts, PerfDash | 3 d |
| G12 | contenteditable + Selection/Range with geometry (getClientRects, caretRangeFromPoint), beforeinput/input | CodeMirror, TipTap | 5 d |
| G13 | ResizeObserver, IntersectionObserver (real, layout-driven) | CodeMirror, Chartjs | 1 d |
| G14 | JS stack limit vs native thread stack (the NewsSite-Next SIGSEGV) | News-Next, safety for all | 0.5 d |

Total: about 26 working days by these estimates (hypothesis). With G1-G7 (about 9 days) the probe predicts
these could complete: ES5, ES6-Webpack-CD, React-CD, React-Redux, Backbone, Angular-CD, Vue, jQuery,
Preact-CD, Svelte-CD, News-Next, News-Nuxt -- 12 of 20, assuming no further gaps hide behind the first error
of each (likely: each probe stopped at its first uncaught error).

## The SIGSEGV (finding, no red test yet)

`SiteProbe` on NewsSite-Next killed the JVM (exit 139, no hs_err file) with the default thread stack; the
same run with `java -Xss64m` completed with no error. Hypothesis: QuickJS's stack limit (its default is
1 MB of native stack for JS recursion checks) is not below the real stack left on the calling thread, so deep
JS recursion overflows the native stack before QuickJS throws `RangeError`. On the phone the JS runs on
whatever thread the shell calls JNI from; if that thread's stack is smaller than QuickJS's limit, the app
crashes the same way. Counted as a suspicion until a red test reproduces it (step 1 of phase 3).

## Not done in this phase

- Running the runner's test steps: impossible before G1 + G2. The probe loads each workload as a top-level
  page, which is not the same as inside an iframe driven by the runner.
- Rendering correctness of the workloads (Speedometer does not check output; it measures time). Layout cost
  inside the frame is counted, so G2's frame layout must be real, not skipped.

## G2 design: iframes as realms in the page's runtime (2026-10-19 20:50, before code)

Facts it rests on (read, `vendor/quickjs-ng/quickjs.c:17903`): a C function runs with the context it was created
in (`p->u.cfunc.realm`), so a native method from the frame's prototypes, called by the runner's JS, sees the
frame's context and `JS_GetContextOpaque` gives the frame's JsPage. Objects cannot cross runtimes, so the frame
must be a second context in the page's runtime, not a page of its own.

- **One JsPage per document**, top or frame. A frame JsPage has `parent` (the JsPage holding the `<iframe>`) and
  `frame_element` (its node there); the parent lists its frames. Same runtime, its own JSContext (realm: own
  globals, prototypes, `window.MouseEvent`), own Document.
- **Wrapper identity:** the wrapper opaque carries a realm id next to the node index (64-bit ABIs only: arm64-v8a,
  x86_64), so a node from another document passed to `appendChild` is refused instead of read as a node of this one.
- **Lifetimes:** the frame's Document (DOM, JsPage struct, wrapper/listener/timer arrays) lives in a frame-document
  arena, made when the frame navigates and destroyed at its next navigation, the iframe's removal, or the page's end.
  Its JS objects live in the runtime, i.e. the page arena (the runtime has one allocator). So a frame cannot end
  by dropping an arena: frame teardown frees every JSValue the frame JsPage holds, clears the context opaque (later
  calls throw "page gone", the existing path), `JS_FreeContext`, runs the GC, then destroys the frame arena. Freed
  JS memory returns to the page arena's size-class lists and is reused by the next frame; peak, not sum, is what
  the page arena keeps (to be measured across the 210 frame loads of a run).
- **Loading:** setting `src` on a connected iframe (or inserting one with `src`) queues a frame navigation in
  `JsPageRequests`; the shell fetches and parses it like a page, then calls `js_tab_frame_navigate` (creates the
  frame JsPage + prelude), runs its scripts through `js_frame_run_script`, and `js_frame_dispatch_loaded` fires
  DOMContentLoaded/load inside and then `load` at the iframe element in the parent. Before the first load,
  `contentDocument` is an about:blank frame made on insertion.
- **Event loop:** microtasks are runtime-wide already (one job queue). Timers, rAF callbacks and requests are per
  JsPage; the tab-level calls (`js_tab_run_timers`, `js_tab_run_frame`, `js_tab_take_requests`) walk the page and
  its frames.
- **Layout:** the iframe is an atomic box (CSS width/height, default 300x150); the frame document is laid out at
  that width for its own geometry (`getBoundingClientRect` inside it, the runner's forced layout). Painting the
  frame's display list inside the parent's is a later step (Speedometer measures time; the phone should still show
  the workload, so it is wanted, not required for numbers).
