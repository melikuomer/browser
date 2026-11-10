# browser

**Goal (owner, 2026-10-18):** a mobile browser written from the ground up.
For now only tabs, a URL bar and JavaScript. The JS engine is vendored, not
written.

## Design (milestone 1 approved and built, 2026-10-18)

Grouped by lifetime (see the owner's rule): process (HTTP client, tab list,
font table), tab (URL, history, console text, display list), page (DOM arena,
its own JS runtime + context, listeners, timers; milestone 3 moved these from
tab to page), page load (response bytes, tokenizer state), frame (layout
scratch, display list bytes). Memory per lifetime: see "Memory" below.

- **JS engine:** QuickJS-ng, vendored as C source under `vendor/quickjs-ng`
  (pinned commit, license file kept). Small (~1 MB .so per ABI), embeddable,
  ES2023. Hypothesis, not measured: startup well under 10 ms per context.
  V8/Hermes rejected: V8 is a build project of its own; Hermes favours
  precompiled bytecode over arbitrary page scripts.
- **Core in C via the NDK** (r30 is installed): HTML tokenizer and a
  simplified tree builder, the DOM as a per-tab arena, block/inline text
  layout producing a display list, and the JS ↔ DOM bindings. One JNI seam.
- **Thin Java shell** (Java, not Kotlin: no Gradle, see JOB-RULES.md): tab strip, URL bar, a custom View that replays the
  display list with Canvas. No WebView anywhere.
- **Networking:** the platform's HttpURLConnection for HTTP + TLS. Writing
  TLS is out of scope; this is the one non-handmade layer besides QuickJS.
- **First JS surface:** console.log, document.title, getElementById,
  querySelector(All), textContent, createElement/appendChild, click
  listeners, setTimeout. No CSS beyond defaults (block vs inline, headings,
  links) until asked.

## Memory: one arena per lifetime (owner INBOX 2026-10-18 16:20; built in milestone 3)

- **Page arena** = the Document's arena (`src/c/arena.c`, made at parse). Holds the DOM, the
  page's own QuickJS runtime (JS_NewRuntime2 with JSMallocFunctions on the arena's
  size-class free lists), JsPage, wrappers, listeners, timers. A page ends in one
  `arena_destroy`; no object is visited. **Page load**: tokenizer + tree builder arena,
  dropped after parse. **Frame**: layout scratch + display list in a JNI-held arena,
  reset after each copy to Java. **Tab**: the console buffer, read in place. **Process**:
  JsProcess, font table (static).
- Why a runtime per page: JSMallocFunctions are per runtime, the only allocator hook
  QuickJS has; it also makes values from an old page unreachable by construction.
- Measured (gcc 14 -O2, host, median of 21; tests/measure/run.sh, logs in PROGRESS.md):

  | per page load | before (shared runtime, libc) | after (arenas) |
  |---|---|---|
  | allocation calls, example.com copy | 145 | 10 |
  | allocation calls, demo + 20 clicks | 288 | 11 |
  | page phase (navigate + scripts + load events), example.com / demo | 260 / 491 us | 218 / 425 us |
  | teardown (incl. next blank page), example.com / demo | 258 / 289 us | 218 / 225 us |
  | layout / interaction allocation calls | 3 / 65 | 0 / 0 |
  | blank tab live bytes | 207 KB | 262 KB |
  | demo page arena | n/a | 328 KB reserved, 309 KB used |

  Rejected after measuring: JS_FreeRuntime before the arena drop (+70-90 us per
  navigation); doubling chunk sizes (8 calls instead of 10-11, but 459 KB reserved).
- QuickJS-ng v0.17 already pools objects <= 512 B in 4 KB blocks, so "before" was
  never one malloc per JS object; the arena removes the rest and the frees.

## Milestones (each ends in an installable debug APK)

1. Shell: tabs + URL bar, fetch, show page text. JNI + QuickJS built for
   arm64-v8a and x86_64, a JS console line per tab.
2. HTML → DOM → text layout with headings, paragraphs, links that navigate.
3. Inline `<script>` and `src` scripts against the DOM API above, re-layout
   after mutation.

## Decisions (owner, 2026-10-18)

- Milestone 1 now; milestones 2-3 after the weekly usage reset
  (2026-10-19 ~15:00). Changed 08:33: owner said "keep on browser work" after
  milestone 1 finished, so milestone 2 is queued now (usage guard 90% weekly).
- Runs on a second queue worker beside daily-learn. The queue allows one
  running job per project (lanes), redroid is shared under
  `~/.claude/locks/device.lock`, and the build avoids Gradle so two
  projects' builds fit in 4 GB (see JOB-RULES.md).

## Next step

Milestone 1 done (#21, snapshots/m1/browser-m1.apk). Milestone 2 done (#24, snapshots/m2/browser-m2.apk).
Milestone 3 done (#27, snapshots/m3/browser-m3.apk): page-lifetime JS, DOM bindings, events, timers, external
scripts, arenas per lifetime. Milestone 4 done (#28, snapshots/m4/browser-m4.apk): session persistence, stored pages with
revalidation, bottom toolbar. Milestone 5 done (#29, out/browser-m5.apk): forms, keyboard, submission, URL bar search.
Pending: the owner's phone check of m5 (typing in Turkish, select list, keyboard not covering the field), and a
decision on the default search engine (Google shows no results without its own JS; see "Milestone 5 status").

## Vendored

- QuickJS-ng v0.17.0, commit `6d46d07d04041b40f4f49eaa7fdebe44c314c699`, in
  `vendor/quickjs-ng` (library sources + LICENSE only; see `VENDORED.txt` there).

## Milestone 1 status (2026-10-18, queue item #21)

Built and statically checked, not run on a device (owner: no emulator). Build
`scripts/build.sh [--clean]`, static checks `scripts/check.sh`, host tests
`tests/run.sh`. Details and logs: `PROGRESS.md`.

## Milestone 2 status (2026-10-18, queue item #24)

Built and statically checked, not run on a device. Host suites `tests/run.sh` (7 suites), fuzzing
`tests/fuzz.sh [seconds] [seed]` (gcc ASan+UBSan). C core: `src/c/html_tokenizer.c`, `html_tree.c`,
`dom.c`, `layout.c`; display list format in `src/c/layout.h`. Details and logs: `PROGRESS.md`.

Milestone 3 (DOM API, page-lifetime JS context) is queue item #27, started 16:07 (+03).

Download page: https://claude.ai/artifact/VRUyCgkY9esC5v5yf4Pi79 (private; republished from download-page/index.html by the tmux session on request, owner reconfirmed 2026-10-19; check with scripts/verify-download-page.py first)
Milestone 4 (session persistence, saved last pages, bottom-reachable controls) is queue item #28; it runs after #27 in the browser lane. Owner rule 2026-10-18 16:20: arenas by lifetime, fewer mallocs, measured (INBOX.md).

## Milestone 3 status (2026-10-18, queue item #27)

Built and statically checked, not run on a device. C: `src/c/arena.c` (lifetime arenas),
`js_seam.c` (process/tab/page, budgets, page-arena JSMallocFunctions), `js_dom.c` (bindings,
events, timers), `selector.c`; Java: `PageScripts.java` (fetch + run external scripts in
order). Host suites `tests/run.sh` (15 suites), fuzzing `tests/fuzz.sh` (HTML then JS DOM
sequences), allocation measurement `tests/measure/run.sh`. Demo page:
`tests/fixtures/demo.html`. Not supported, by decision: onclick-style attributes, string
callbacks to setTimeout, document.write, Event constructor / dispatchEvent / click(), module
scripts, live collections (children and querySelectorAll are snapshots), CSS beyond
`style.display = 'none'`. Details and logs: `PROGRESS.md`.

## Milestone 4 status (2026-10-18, queue item #28)

- **Session** (`Session.java`): tabs, active tab, each tab's history with the current
  index and a scroll position (CSS px) per entry, console text (last 32 KB per tab).
  Versioned big-endian binary with CRC-32 and hard limits; written temp + fsync + rename
  on every navigation, tab change and onPause (io thread); a bad file becomes
  `session.bad` and the app starts with one empty tab.
- **Page store** (`PageStore.java`): last 30 pages, 25 MB cap, oldest (by fetch time)
  evicted, one file per page named by FNV-1a of the URL. Measured against one
  append-only file + index (logs/171407-measure-pagestore.log): restore of one page
  2.40 vs 2.13 ms, save with eviction 13.8 vs 81.8 ms; file per page chosen because a
  cold start loads one page. Back, forward and restore show the stored copy at the
  entry's scroll position with a "Saved copy from HH:MM, updating" line, then replace
  it with the network's copy (scripts run on both).
- **Restore cost** (host, logs/172137-measure-m4.log): 10 tabs x 20 entries, 2.25 ms
  median, 22.1 ms with a cold JIT. Background tabs load when first shown (decision:
  restoring all 10 pages at startup would cost 10 parses and 10 JS runtimes for pages
  nobody is looking at). Phone numbers not measured.
- **One-handed UI**: the top bar is gone. Bottom toolbar: back (long press: forward),
  URL field (shows the title at rest, the URL when editing; the keyboard pushes the bar
  up), tab count (opens the tab strip above the bar), console toggle. Swipe up on the bar
  focuses the URL field, left/right switches tabs. The root view pads its bottom by the
  larger of the system bars / keyboard and the mandatory system gesture inset, so swipes
  start above the system's home-gesture area.
- Not handled: the stored copy does not keep external scripts (they are fetched again,
  and fail offline with a console note); no forward button (long-press back); history
  capped at 100 entries per tab; timers of background tabs keep running.

## Milestone 5 status (2026-10-18, queue item #29)

- **The "73"** on the owner's m4 screenshot was the battery percentage in the status bar: edge to edge (target 35+) put
  our white root behind the bar, Theme.Material.Light asked for white icons, and only the number drawn dark inside the
  battery pill showed. MainActivity now asks for dark system bar icons. Inference from the screenshot + code; not seen on
  a device. The page itself (4 host fetches with the app's headers, laid out at 412 px) draws no "73".
- **Forms** (`src/c/form.{h,c}`): control state lives in the page arena next to the DOM (Document.controls, a node ->
  control index made on first use, so pages without forms allocate nothing). Attributes are defaults, FormControl holds
  the dirty value/checked/selected, which is what makes reset()/defaultValue work. Each value has its own arena block,
  resized in place, so typing does not grow the string pool (tested: 2000 edits, 0 bytes of arena growth).
- **Editing**: one hidden platform EditText mirrors the focused field; the IME (composition, autocorrect, Turkish i/I)
  stays Android's and the page gets the field's whole state after each change (form_edit_sync converts UTF-16 offsets to
  UTF-8). Rejected: a custom InputConnection on the PageView, a second IME implementation nobody can test without a phone.
- **Submission**: the entry list and application/x-www-form-urlencoded per the HTML/URL specs (form.c), turned into a
  navigation by the shell (Page.submissionUrl; POST via Page.load(url, body), answers never stored). Enter = implicit
  submission (default button's click, or a submit event when the form has one text field).
- **Search**: text that does not look like an address (Page.looksLikeAddress) searches. Google default, DuckDuckGo via a
  long press on the URL field; stored in the session file (version 2; version 1 still loads). DuckDuckGo uses
  html.duckduckgo.com/html/, its endpoint for clients without full JS.
- **Measured: Google search shows no results here.** The submitted URL answers 200 with a JS-required interstitial
  (`<noscript>` meta refresh to /httpservice/retry/enablejs; we lay out 7 text items: "Google Arama'ya erişme konusunda
  sorun yaşıyorsanız..."). DuckDuckGo's HTML endpoint returns results (100 text items, 89 links laid out at 412 px).
  Host fetch from this VM, out/m5-google/{search,ddg}.html, 2026-10-18 18:5x; not checked on the phone.
- **Cookies are not in scope**, so: no staying signed in anywhere; POST forms protected by a session cookie or CSRF token
  tied to one (most logins, carts, comment forms) fail; sites that set a consent cookie before showing content (Google
  in the EU, many news sites) loop or block.
- Not handled: file/date/colour/range inputs (boxes, never submitted), multipart/form-data and text/plain enctypes
  (sent urlencoded), `<noscript>` content, `<meta refresh>`, `<datalist>` suggestions, input pattern/required
  validation, the fieldset first-legend exemption, IME composition underline only refreshes on the next text change,
  back to a POST result re-GETs it.

## Milestone 5.1 status (2026-10-18, INBOX 19:00/19:10)

- **Web globals** pages expect: src/js/prelude.js (JS) over src/c/js_web.c (natives). The prelude ships as an APK asset; the shell
  hands it to C once, C compiles it to bytecode once per process (4.5 ms host), and each page runs the bytecode with a private
  `native` object. Storage: localStorage per origin in a process-lifetime arena (in memory only; persistence is a follow-up),
  sessionStorage per tab. MutationObserver hooks cost one integer compare per DOM mutation while no observer is connected.
- **Measured cost** (tests/measure/prelude_bench.c, host gcc 14 -O2, 41 runs): +519 us and +196 KB page arena per navigation
  (example.com 230 -> 749 us). Down from +700 us / +328 KB by dropping source text from the bytecode and building navigator,
  screen, storage and window.origin on first use. Splitting the prelude into separately loaded parts is the next lever (~200 us
  of the remainder is reading bytecode).
- Deliberately absent: fetch, XMLHttpRequest, WebSocket, cookies (document.cookie reads ""), document.write,
  navigator.userAgentData/serviceWorker/clipboard/sendBeacon. matchMedia never matches (owner's call). Remaining site errors on
  the host: DuckDuckGo DocumentFragment, Kagi HTMLDetailsElement (PROGRESS.md).
- out/browser-m5.1.apk (sha256 761dbeb9...). Milestone 6 is parked after its C side (PROGRESS.md "PARKED m6").

## Milestone 5.2 status (2026-10-18, INBOX 19:05)

- **Error log**: src/c/error_log.{h,c}, one static 256 KB ring (256 slots x 1 KB: time, monotonic ms, tab, kind, URL 192 B, source
  96 B, message 688 B), no allocation ever, oldest overwritten, a sequence number written last per slot so a crash dump never reads
  a half-written entry. Kinds: js-uncaught, js-console-error, missing-web-api, network, http-status, parse-limit, native-crash,
  java-crash. Nothing reaches the disk in normal use. Crash: sigaction SEGV/ABRT/BUS/FPE (alternate stack, write(2) only) ->
  files/crash-<unix>-<signal>.log, then the previous handler is restored and the signal re-raised (Android's tombstone still
  happens); Java's default uncaught-exception handler writes the same file. Next start offers the crash file for export once.
  Export: console "Log" button -> text file (app/build, APK SHA-256, Android, device, locale, last 20 navigations, the ring) ->
  share sheet through LogProvider (hand-written ContentProvider, read only, two directories).
- **Measured** (host, PROGRESS.md "Milestone 5.2", logs/200525-measure-error-log-ab.log): allocation calls per load identical with
  logging on and compiled out (10 / 12 / 17 for example.com / demo / google); page-load and JNI cold-start differences under the
  noise floor (same-build spread 5-200 us and 76-192 us); one log call 140 ns.
- Caveats: the alternate signal stack is the installing thread's only (other threads' stack overflows are not caught); entries
  from the shell (network, http-status) carry the shell's tab number, C's entries C's own; localStorage and the ring are memory
  only.


## Milestone 7 status (2026-10-18, queue item #37: CSS starter set)

- **Parser** (css.c): sheets, style attributes, @media (nested), recovery by brace matching; values stay text, parsed by the
  cascade. **Selectors** (selector.c): descendant/child/+/~, attribute operators and the i flag, structural pseudo-classes, :not,
  :link (:visited never matches: there is no history), ::before/::after, specificity.
- **Cascade** (style.c): UA sheet (process lifetime) < presentational attributes (bgcolor, width, align, cellpadding, <font>...,
  as zero-specificity author declarations) < author rules < style attribute < !important; rule buckets by id/class/tag; an ancestor
  filter (2048-bit, per element, on a depth stack) drops descendant/child rules before the matcher walks ancestors; one candidate
  pass yields the element's, ::before and ::after rules; font-size first so em is the element's own; var(), calc() (px + %),
  media queries against the viewport. Styles stored per element (slot index per node), page arena.
- **Layout** (layout.c): box model, backgrounds, borders, radius, text-align, line-height, list markers, inline-block atoms,
  flex (row/column, wrap, grow/shrink with a min-content floor), absolute/fixed/relative, translate(), overflow clips, fixed
  layers, and an auto table layout (shared column widths from min/max-content, colspan, px widths, vertical-align, row heights).
- **Measured** (host, tests/measure/style_bench.c, median of 21, logs/*-measure-style.log): see PROGRESS.md "Milestone 7".
  CSS speed pass (INBOX 22:25, measured, logs/233113-measure-style.log, host gcc -O2, median of 21): wikipedia style+layout
  19.3 -> 9.6 ms (target <10: met, with little margin), page arena +2.89 MB -> +0.86 MB (target <1 MB: met); hackernews 3.4 ->
  2.4 ms / +538 -> +98 KB; kagi 5.9 -> 3.6 ms / +1.10 MB -> +435 KB; duckduckgo 3.5 -> 2.1 ms / +694 -> +302 KB. What did it,
  each measured on its own (PROGRESS.md "CSS speed"): style sharing (wikipedia 2294 elements -> 512 stored styles; cascade
  11.9 -> 9.5 ms, -0.85 MB); a per-walk selector cache (ids, class hashes; tag tests by TagId) 9.5 -> 6.9 ms; sheets parsed
  into per-thread scratch and copied into the page arena once at exact size, comments blanked in place in the page's own
  text (parse +1.46 MB -> +357 KB); style-attribute and hint declarations parsed once per distinct text instead of 28 bytes
  of per-node arrays; table-driven sheet scanners (parse 5.3 -> 2.5 ms); pseudo styles sorted and binary-searched (layout
  asked elements x pseudos); the ancestor filter at 2048 bits (256 saturated on deep chains) 10.3 -> 9.7 ms.
  Costs moved, not removed: per-thread process-lifetime scratch outside the page arena, grown to the largest page seen
  (styles ~1.1 MB for wikipedia's 2294 elements, sheet arrays ~0.4 MB, selector cache ~0.15 MB, share table 224 KB static).
  Sharp edges: sharing keys on a 64-bit hash of the matched rule list, and parsed declaration runs on a 64-bit hash of their
  text; a collision would apply the wrong declarations (odds ~2^-64 per pair). Rules with :hover/:focus/:visited... are left
  out of the buckets (they cannot match here). Still whole-page restyle on any DOM mutation.
- Not handled: rowspan, percentage cell widths, <col>, border-collapse, floats (laid out as blocks), grid (as block), sticky,
  transforms other than translate, :hover and other state pseudo-classes, @font-face/web fonts, @import, background images,
  linked sheets in the page store (refetched; offline copies render unstyled).

## Milestone 7.2 status (2026-10-19, queue item #39, INBOX 23:15 + 00:05)

- **First paint**: Page.fetchInParallel (6 per page load), each distinct stylesheet once (a repeat cascades at its last
  position: same result), connections reused (no disconnect after a full read), external scripts download on
  scriptFetchPool while sheets download; the page is shown after HTML + sheets and its scripts run when they arrive
  (MainActivity.runPendingScripts). Load bar: 3 dp strip above the bottom bar, Tab.progress by phase. Measured on the host
  (tests/measure/first_paint.sh, IPv4 only; this VM's resolver takes 5 s per AAAA lookup), github.com Go -> first layout:
  cold 4.5-5.0 -> 2.3 s, warm 2.7-3.0 -> 0.7 s; CPU part 823 -> 197 ms. Phone not measured.
- **Layout**: percentages against the 1e6 px measure width act as auto (definite_length); no centering/auto margins inside
  measures; anonymous flex items for text; controls and images as flex/absolute items stay atomic and take CSS width/height,
  forced widths, author background/border/radius/color and padding; overflow clips cap the page width (Layout.clip_right)
  but never a measure; fixed boxes never widen the page; visibility:hidden paints nothing; inline-blocks sit on their
  last line's baseline; alt-text boxes are cut to the line. Style: media range syntax, background shorthand resets the
  color (gradients/url() leave the box transparent), box-sizing: inherit.
- **Network**: Page.requestForm percent-encodes request URLs as a browser's URL parser would (raw spaces in Kagi's
  redirects gave 400); Sec-Fetch-* headers (m.facebook.com refuses navigations without them); host JDK needs
  sun.net.http.allowRestrictedHeaders for Sec-* (set in Page).
- **JS**: getElementsByTagName / getElementsByClassName (snapshot arrays).
- **Tools**: tests/Screenshot.java fixture mode (`name=fixture:<f>@<url>`, saves scripts and the console), tests/probe.sh
  (LAYOUT_TRACE), tests/suite.sh (single suites), tests/Replay.java (redirect chains with/without the jar),
  tests/measure/first_paint.sh.
- Not done / not confirmed: status bar overlap (not reproducible on the host; display lists balanced on six fixtures);
  the Google 400 itself (the chain returns 200 now; same cause is a hypothesis); GitHub's sign-up container is
  shrink-wrapped narrower than Chrome would make it (hypothesis: ~330 px in Chrome, not measured); facebook draws
  nothing (its UI is script-built); overflow-x:clip also clips vertically here.
- out/browser-m7.2.apk (versionCode 11, 0.7.3-m7.2, sha256 968434fe...), snapshots/m6/browser-m6.apk kept.

## Milestone 7.3 status (2026-10-19, queue item #40, INBOX 00:12 + 17:45)

- **Diagnostics**: QuickJS patched (vendor/quickjs-ng/VENDORED.txt) to say "<class>.<method> is not a function"; the
  error log keeps the end of long sources (line:column). Every remaining error in the dotnet, wikipedia portal and kagi
  fixtures was mapped to its column and fixed or explained (PROGRESS.md "Milestone 7.3").
- **DOM/JS added**: DocumentFragment, cloneNode, matches/closest, ParentNode/ChildNode methods, createRange's
  createContextualFragment, crypto.getRandomValues/randomUUID, Event/CustomEvent/createEvent/dispatchEvent, dataset,
  reflected attributes (C table), NodeList.item, getAttributeNames, createHTMLDocument (detached shim), document.fonts,
  visualViewport, fetch/XMLHttpRequest (src/js/net.js through MainActivity.pollNet), minimal Intl (src/js/intl.js),
  performance.timing with real request times. Selectors: :is/:where/:not(list)/:has, -of-type, :scope,
  :placeholder-shown, end-of-input closing.
- **Shell**: custom search engine (Session v3; never in the error log), console commands, frame-targeted forms not
  submitted (DuckDuckGo's bot check).
- **Measured**: prelude per page +290 us over m7.2 (logs/182032-measure-prelude-m73.log; the JS reflection table was
  +520 us before it moved to C).
- Not done / not confirmed: YouTube not re-checked on a fixture; CORS preflight; synchronous XHR; github signup (DataDome
  bot wall); marginalia's null is the page's own; google home's other columns not reproduced on this host's HTML.
- out/browser-m7.3.apk (versionCode 12, 0.7.4-m7.3, sha256 59f17f9c...), snapshots/m7.2/browser-m7.2.apk kept.

## Google's "unusual traffic" page (HTTP 429), recorded 2026-10-19 (#40 (6))

Google answers some searches with /sorry (HTTP 429, a CAPTCHA) on the owner's Turkish mobile network even with m7.1's
cookies, Chrome-shaped User-Agent and Accept-Language. That decision is Google's, per network address (carrier NAT
shares addresses between many users); a browser cannot clear it from its side. What the browser can do is done: the
page is shown, logged once (http-status), and the CAPTCHA's own script fails (it needs iframes). DuckDuckGo or a custom
engine (URL-bar long press, m7.3) avoid it.

## Next goal (owner, 2026-10-18 23:20; clarified 23:32)

After the weekly usage reset (2026-10-19 ~21:50), no deadline: run Speedometer 3.1 (https://browserbench.org/Speedometer3.1/)
and work toward surpassing Chrome's result on the owner's phone, Samsung SM-S721B,
Android 16. Baseline: reports/speedometer/chrome-baseline-2026-10-18.json
(Score 24.91, Geomean 41.63 ms). Queue item: milestone 8 (gap report and JS speed
measurement first).

## Milestone 8 verdict (2026-10-19, queue item #38; reports/speedometer/gap-report.md, js-speed.md)

- **Running it:** nothing runs today. The runner is one ES module (main.mjs) and drives every workload inside a
  same-origin `<iframe>`; the browser has neither (gap report G1, G2). After modules, iframes, click()/event
  constructors/elementFromPoint and the small globals (G1-G5, ~6.5 days estimated, hypothesis), the probe predicts
  12 of 20 workloads can complete (TodoMVC ES5/ES6/React x2/Backbone/Angular/Vue/jQuery/Preact/Svelte, both
  NewsSites) with Comment nodes and `<template>` (G6-G7). Web components + shadow DOM (WebComponents, Lit,
  Perf-Dashboard), SVG/canvas (Charts x2, Stockcharts) and contenteditable (CodeMirror, TipTap) are each multi-day
  pieces; all 20 is ~26 days by the same estimates. Per-workload numbers on the phone become possible for each
  workload as it completes; the runner prints per-suite times even when the total is not comparable.
- **Beating Chrome's total (Score 24.91) is not reachable with QuickJS.** Measured on the host (n=5): QuickJS-ng is
  22x slower than V8 by geomean on Octane-style code (4.9-80x) and 6.4-8x on the TodoMVC-ES5 logic; it is within
  0.8-2.8x of V8 with its JIT turned off. The gap is V8's JIT tiers. Estimated JS share of Chrome's time is
  20-60 % per workload (reasoned, not profiled), so the JS part alone under QuickJS would take several times
  Chrome's whole time even if our DOM, style and layout cost nothing. Workloads where Chrome spends mostly
  parser/DOM/layout time (TodoMVC-ES5's DOMParser re-render, the Complex-DOM style/layout) are the only places a
  lean C core could get close on a per-workload basis; that is a hypothesis to measure once they run.
- **What beating the total would require:** a JIT-tier engine (V8 or JavaScriptCore, each a build project and a
  multi-MB library, rejected for milestone 1) or writing a JIT for QuickJS (months). Neither is in this
  milestone. Reasonable target instead: all or most workloads completing, per-workload times reported next to
  Chrome's, and the C-side costs (parse, style, layout per step) measured and pushed down.
- **Update 2026-10-20 (m8.2, queue item #38 resumed):** all 20 workloads run to the end with no uncaught error on the
  host, through the real 3.1 runner, one at a time and in one full run (58/58 steps; PROGRESS.md milestone 8). Landed:
  G1 modules, G2 frames (+ their stylesheets and fetch), G5-G13 minus drawing (canvas and SVG accept calls, draw
  nothing), custom elements + shadow DOM with scoped adopted sheets and :host (no slots), Range/Selection. Measured
  where host time goes (tests/measure/profile/phases.sh, -DBROWSER_TIMING counters): Complex-DOM workloads were
  ~90 % full restyles; incremental restyle (changed subtrees only) and a per-page layout box cache cut Preact-CD
  774 -> 121 ms, Svelte-CD 756 -> 80, ES6-CD 1062 -> 441, CodeMirror 590 -> 341 (host -O1 -g, n=1 per workload, the
  VM's load varies 30 % between runs: treat as direction, not precision). Still JS-bound (interpreter) or not yet
  profiled: React x2, jQuery, Nuxt, Stockcharts. No phone numbers exist yet: the owner's run of m8.2 is the first.

## Milestone 8.3 status (2026-10-20, queue item #41: Speedometer on the phone)

- From the owner's m8.2 screenshots, each reproduced on the host first (tests/speedometer-phone.sh: mirrored runner,
  SiteProbe with the app's layout path, PNGs and taps) and fixed with a red test (PROGRESS.md "Milestone 8.3").
- **Layout width**: `<meta name=viewport content=width=N>` (N >= 200) is the layout width; PageView zooms out by
  screen/N (one `scale` for every CSS<->device conversion). Pages without the meta keep the device width (no 980 px
  fallback: no pinch zoom to get out of it).
- **Canvas background** from the root, else body (Speedometer's body is 0 px tall); **negative margins** collapse
  (CSS: max positive + min negative). The "faded grey" was light text on white, not an animation.
- **Taps vs stale geometry**: the layout viewport height is process-global; the shell learned new heights without
  re-laying out, so hit tests used a layout the screen did not show. JsTab now keeps the height of its shown list;
  hit tests use it and take_dirty reports staleness; PageView reports height changes. (Phone cause inferred from the
  screenshot: the 556 px keyboard-up height.)
- **Frames painted**: iframe is an atomic box; layout paints the frame document inside it through a resolver the
  JS seam registers (Document.script_page). Frame links/images/fixed layers are not carried over. Host cost: 3-29 ms
  of display-list layout per workload over 5-7 layouts (logs/032233-speedometer-suites-m83.log, -O1 host, not phone).
- **Results**: <progress> value/max; fragment links (location.assign + hashchange) and fragment-only back/forward
  without a load; min()/max()/clamp() compared inside calc(); absolute descendants clipped by positioned overflow
  boxes; `<a download href=blob:>` -> share sheet (MainActivity.saveDownload, LogProvider).
- Not done: transitions/animations (end state shows at once; no transitionend events), rotate(), direction:rtl
  ellipsis, author styling of <button> (border/radius/font), SVG/canvas drawing, the logo (off the 850 px page by
  design), navigator.clipboard (absent on purpose).
- out/browser-m8.3.apk (versionCode 16, 0.8.3-m8.3, sha256 679656b2...), snapshots/m8.2/browser-m8.2.apk kept.

## Milestone 9 status (2026-10-20, queue item #42: html5lib-tests conformance)

- Corpus: vendor/html5lib-tests at 9329e64 (last commit with tree-construction/; it moved to WPT). Harnesses:
  tests/html5lib_tool.c + tests/html5lib.py, suites html5lib_tokenizer / html5lib_tree in tests/run.sh with
  known-failure lists (tests/html5lib-known/, now empty). Parse errors are not compared (not tracked).
- Baseline -> now: tokenizer 56.1 % -> 100 % (6976/6976; 60 skipped: CDATA-state starts, xmlViolation), tree
  52.5 % -> 100 % (1765/1765; 27 #script-off skipped: scripting is always on). reports/conformance/html5lib-baseline.md.
- What changed: full named-reference table (generated from the corpus), tokenizer states per spec (doctype ids and
  quirks, comments, script-data escapes, NUL, EOF), a spec tree builder (src/c/html_tree.c: modes, adoption agency,
  foster parenting, templates, foreign content, fragments for innerHTML, quirks, 2025 select parsing).
- Parse time (tests/measure/parse.sh, gcc -O2, median of 21), baseline -> now: wikipedia 9313 -> 8208 us, github
  13457 -> 11725, google-home 4158 -> 2237, google-search 1566 -> 346, hackernews 938 -> 822. The first spec builder
  was 30-90 % slower until tag tests switched on TagId and tag_lookup became a binary search (PROGRESS.md 04:16).
- Cost: APK 3.31 -> 3.74 MB (entity table + builder). out/browser-m9.apk (versionCode 17, 0.9.0-m9, sha256
  9f89cf5f...), snapshots/m8.3/browser-m8.3.apk kept. Download page m9 verified, not published.

## Milestone 10 status (2026-10-20, queue item #43: web-platform-tests)

- WPT checkout: ~/tools/wpt, sparse, pinned at 819e9fa2265c0639a4f64b9d125d6424335266a4 (2026-10-20), ~140 MB,
  outside the repo on purpose. scripts/wpt-checkout.sh recreates it (paths listed there; m10 added /interfaces/,
  /html/canvas/resources/, /wai-aria/scripts/ and web-animations' helpers after the baseline ran: the canvas and
  idlharness tests 404'd their helpers in the baseline).
- Harness: tests/wpt/wpt.sh -> run.py (discovery, skips by reason, report, --combine, --diff, --list/--expect) ->
  server.py (static, .sub. substitution, .any.js/.window.js wrappers, testharnessreport hook, .headers,
  WebIDLParser alias) -> WptRunner.java (one JVM; the app's own load path; images pumped like the shell; reftests
  at 800x600 through Screenshot.render with WPT's fuzzy rule). Ahem is in src/assets and the font table.
- Baseline (m9 build frozen in /tmp, runner as of 05:39): reports/conformance/wpt-baseline.md and .json.gz (raw
  per-directory output is git-ignored). XHTML testharness tests are skipped as "xml document" after the baseline
  (no XML parser; their CDATA scripts never ran), as are tests whose own helper scripts need Python handlers.
- After m10 (build 6c7105f): 16211 tests run, 3906 passed (baseline 3415), subtests 95584 passed (baseline 47499);
  560 newly passing, 60 newly failing (3 bugs fixed after, the rest earlier accidental passes) -> reports/conformance/
  wpt-m10.md. tests/run.sh suite wpt_fast: 335 fixed tests (tests/wpt/fast-subset.txt, fast-expected.json; refresh
  both with tests/wpt/make-subset.py and run.py --write-expect when a change is meant), fails on regressions only.
- Behaviour changes worth knowing: script-inserted <script>s run (they never did), script-inserted <style> and
  stylesheet <link>s apply, <img> src changes refetch, image load/error events fire, named access on window,
  :lang()/:dir() match. Cost: style+layout +2.7 % on wikipedia (its 34 :lang() rules), +1 % elsewhere (PROGRESS 09:30).
- Left (biggest groups): media elements (no playback), frame navigation and form submission into frames, CSS layout
  behind ~75 % of reftests, XML documents (no XML parser; XHTML testharness tests skipped), declarative shadow DOM.
- out/browser-m10.apk (versionCode 18, 0.10.0-m10, 3827159 B, sha256 7c4a7a9d...), checks 18/0; Speedometer 20/20
  workloads finish on the host [logs/095133-speedometer-suites-m10.log]. Download page m10 rendered and verified,
  not published.

## JS engine: can an interpreter beat a JIT? (2026-10-20, queue item #48)

- Research draft with measurements: reports/js-engine/faster-than-jit.md (benchmarks in reports/js-engine/bench/).

## Milestone 11 status (2026-10-20, queue item #47: WPT CSS layout rounds)

- Rounds by measured yield (PROGRESS.md "Milestone 11"): XHTML text rules (CDATA sheets in .xht tests and references
  were one [ ] block that matched nothing: 608 tests at once); borders under content, small author widths, currentColor
  borders, pixel-snapped painting (rect edges, clips, baselines and background tiles on whole device px: PageView.snap,
  Screenshot.snapped); line-height 0 / unitless inheritance / CSS-wide keywords; ::first-letter; background images
  (DISPLAY_PATTERN op, one PageImage per element background, canvas propagation); floats and block formatting contexts.
- Floats: FloatBox per formatting context, painted when the context ends (so a relatively positioned block that
  should paint over a float does not). Not modelled: an ancestor's margin narrowing a BFC beside floats, floats in
  inline formatting beyond "this line or the next", shape-outside.
- Cost, measured (host gcc -O2, 21 runs, interleaved A/B against 31f0d81, logs/125932-measure-style-ab-r6b.log):
  layout part +3.5 % hackernews, +4 % kagi, +7 % wikipedia (its floats are now real floats); style+layout totals
  +0.5..2.5 %. Kept as the cost of the features; parse unchanged within noise.
- WPT harness additions: WPT_DUMP=<dir>/ writes one test/ref PNG pair per test; tests/wpt/build-lib.sh rebuilds only
  out/host/libbrowser.so; reports/conformance/m11/*.txt are the red lists of each round; probe800.txt a fixed
  random sample of 800 failing CSS reftests for quick before/after checks.
- After m11 (build 9730c46): 16211 tests, 6525 passed (m10 3906), subtests 96252 (m10 95584); CSS directories 5333
  passed vs 2921 -> reports/conformance/wpt-m11.md. Rounds 7-9 after the floats: line breaking (src/c/linebreak.h from
  ~/tools/unicode-15.1/LineBreak.txt via scripts/gen-linebreak.py), counters/attr()/quotes (layout.c generated_pass,
  run only when some content has markers), percentage heights and max-height (Layout.containing_height).
- Final cost against m10: style+layout +9.6 % hackernews, +8.5 % wikipedia, others within noise; parse unchanged.
- Known: module-instantiation SIGSEGV in QuickJS (js_free_value_rt <- js_create_module_function, recursing), seen on
  WPT module tests; dumps in logs/hs_err/; queued separately.
- out/browser-m11.apk (versionCode 19, 0.11.0-m11, 3913175 B, sha256 07e25e12...), checks 18/0, download page m11
  verified, not published. Speedometer 20/20 on the host.

## Milestone 12 notes (queue item #51)

- PGO, host reproduction (reports/js-engine/bench/pgo.sh, NDK clang 21, -fprofile-instr-generate/-use, trained on
  micro.js without 4 held-out loops, min of 3 interleaved rounds; reports/js-engine/logs/*-pgo.log): trained loops
  geomean 1.003x (range 0.786x-1.301x: property access/proto/closure loops slower, string/JSON/vdom faster), held-out
  geomean 0.987x (map 0.884x, calls 0.909x, numeric float 1.175x, regex 1.005x). The earlier unverified table
  (1.04-1.19x trained; numeric -6 %, regex -16 % held out) is refuted on this host. Decision: PGO is not adopted on the
  strength of micro loops; the phone run on Speedometer + page loads (part c) decides, with the per-loop table as the
  warning that the interpreter's dispatch loops can lose.

## #55 notes: Kagi visuals, background-* validation, inline SVG

- Kagi's logged-out /search redirects to a login, so its SERP HTML is not on disk; its CSS is (asset 0d8ae6c,
  tests/fixtures/sites/kagi-serp.{0..3}.css and kagi-serp-{search-layout,main-search-results}.css). Facts from it:
  filter checkboxes are `.dropdown .dd-toggle{position:absolute;width:1px;height:1px;margin:-1px;overflow:hidden;
  clip:rect(0,0,0,0);border:0}`; icons are inline <svg> (`#searchFormSubmit svg{width:24px;height:24px}`, ~100 svg
  selectors, no mask-image, no data: URLs); buttons reset with `button{background-color:unset;border:0}`.
  kagi-serp.html is a reconstruction (labelled in the file), not Kagi's markup.
- Decisions: clip: rect() and clip-path: inset() are clip rects around absolute/fixed boxes (other clip-path shapes
  ignored); appearance:none and CSS width/height reach checkboxes. Inline SVG is a replaced box whose shapes become
  PATH display items, flattened in C (arcs/quadratics to cubics, transforms applied); the shell only replays them.
  SVG paint properties are inherited CSS properties fed by presentation attributes (zero-specificity hints), so page
  CSS reaches icons. A <button> holding an svg/img is laid out from its content; it gets the native fill/outline in
  layout unless an author declaration set a background, border or appearance (ComputedStyle.author_box). A UA rule
  `button:has(svg)` was tried first and dropped: a :has() rule in the UA sheet made every attribute change restyle
  the whole document (test_style change_restyles_only_its_subtree: 805 of 805 elements).
- Cost, measured (host gcc -O2, style_bench, 21 runs x 3 interleaved rounds against befd996,
  logs/223724-c55-svg-layout-ab3.log): github style+layout median 35.3 ms -> 38.0-40.7 ms, frame list 49 -> 199 KB
  (176 paths, 27784 floats); kagi 4.51 -> 4.64-4.92 ms; wikipedia and hackernews unchanged (no inline svg drawn).
  strtof was most of the first version's svg time: paint_svg 5.1 ms per github layout with strtof, 1.8 ms with the
  hand-written number parser (logs/223225-c55-svg-layout-ab2.log and the experiment build's counters). paint_svg runs
  153 times per github layout for 17 <svg> elements: some containers lay their content out more than once outside
  measure passes. Not chased here.
- Background validation: css_value_valid drops background-image/position values that fail their grammar at parse and
  in element.style; WPT css-backgrounds 206 -> 208 tests, 221 -> 246 subtests, newly failing 0.

## #56 notes: JS speed part 2 (runtime-library fixes) -- stopped by the brief's rule

- Profiled with an in-process sampler (no perf on the VM): reports/js-engine/m12-part2.md. Runtime-library self time:
  property add 7.5 % / 10.6 %, allocator 5.8 % / 8.5 %, atoms 5.8 % / 6.8 % (React-Redux / Stockcharts); interpreter
  dispatch + call entry 16-19 %, OP_get_field 8.6 % / 4.9 %.
- Measured and reverted: shape transition cache (workloads within noise; it turned in-place shape growth into
  clones: 492k clones on Stockcharts) and a spare arena per size class (within noise). quickjs.c unchanged.
- Decision: item 2 stops (next items are redesigns, >2 days for <3 % expected); item 3 (inline caches) next.

## #61 notes: QuickJS-ng at master 270b8c974a

- Updated from v0.17.0 (24 upstream commits); our three patches re-applied unchanged. Measured: Stockcharts and
  React-Redux 1.6-2.5 % faster on the host (A/B mins 0.984 / 0.982, beyond the +-0.5 % floor), NavierStokes -22 %
  (the GCC 14 dispatch fix; the A/B and js-speed builds use gcc / clang 22 on the host, the APK NDK clang: phone effect
  not measured). test262 subset (tests/test262/run.sh, new) unchanged: 9/18115, all upstream-known.
- Behaviour to remember: page JS can no longer catch InternalError (stack overflow, our budget interrupt) or OOM.

## #60 notes: inline caches stopped at gate 1

- A monomorphic, lazily allocated get_field cache measured +0.2 % to +2 % (slower or noise) on React-Redux and
  Stockcharts medians; gate needed -3 %. Upstream removed its ICs in 2025 for the same mixed results.
  reports/js-engine/m12-part3.md; patch in reports/js-engine/patches/c60-field-cache-gate1.diff. Opcode space note:
  only 4 free opcode values remain in this QuickJS build (short opcodes on).

## #62 notes: Lit style and jQuery bindings (reports/speedometer/m15-style-bindings.md)

- Lit-Complex-DOM's style time was var(): its light DOM sits under Spectrum's .spectrum (~2,300 custom properties)
  and each lookup walked the inherited chain (74M nodes for 67k lookups per iteration). Chains now get a hash index
  every 32 entries (style.c CustomIndex). Workload A/B -41 % (min 0.591, median 0.586, n=15x5). Cost: page arena
  +33 KB on duckduckgo, +4 KB kagi/wikipedia.
- jQuery's binding time was innerHTML (72 % of binding self time; 612 sets, 8.5 MB per iteration). innerHTML now
  builds in the page document (html_parse_fragment_into, a detached holder stands in for the Document node), and the
  tokenizer appends name/value runs and copies input between CRs. Workload -1.7 % min / -3.3 % median: gate (-5 %)
  not met, stopped, kept as its own commit. What is left: the page's append-only node, wrapper and string arrays
  (removed nodes are never reused; doing so needs a wrapper/GC lifetime design). Side effect: html_parse 1.3-2.2x faster.
- Tools: sample.sh BROWSER_SAMPLE_PHASE=js|binding|style|layout, libc frames named, per-binding calls/self/inclusive
  table (bindings.py), customs and innerHTML counters in the timing build.
- out/browser-m15.apk (versionCode 24, 0.15.0-m15, 4007383 B, sha256 d71330e2...), checks 18/0, download page m15
  verified, not published.

## #63 notes: per-URL bytecode cache (reports/js-engine/bytecode-cache.md)

- src/c/script_cache.{h,c}, process lifetime, getCacheDir()/scripts, cap 64 MB (SCRIPT_CACHE_BYTES; the 20 Speedometer
  workloads take 20.1 MB with source text kept, six script-heavy site fixtures 14.5 MB), LRU by mtime down to 48 MB.
  Keyed by URL, checked against source length + 64-bit hash, eval kind and the engine id (build.sh SOURCE_ID as
  -DBROWSER_ENGINE_ID); a checksum is verified before JS_ReadObject. External scripts and modules of >= 2048 bytes
  only (inline scripts would churn on per-query URLs). Source text kept so Function.prototype.toString and line
  numbers do not change between visits.
- Engine patches #63 (VENDORED.txt): JS_ResolveModuleKeepFailed; JS_ReadModule no longer loads imports mid-read.
- Measured on the host under load: CodeMirror compile 281 ms -> cache read 19-22 ms (12.6-15.1x), Nuxt 274 -> 12-13
  ms (20.8-22.7x); site fixtures' script phase on a second visit: facebook 489 -> 240 ms, google sign-in 262 -> 109,
  dotnet 464 -> 404 (median of 5). First visits pay the write: +5 to +16 % of compile time.
- Page scripts now always compile then JS_EvalFunction (what JS_Eval does for a global script); every suite unchanged.
- out/browser-m16.apk (versionCode 25, 0.16.0-m16, 4015575 B, sha256 0137d7b6...), checks 18/0, download page m16
  verified, not published.

## #66 notes: Hacker News layout cost from the table model (reports/conformance/wpt-tables.md, "Follow-up #66")

- layout_block no longer zeroes a TableGrid (184 B) for every block; table_collect does it. HN layout vs pre-#64:
  +5.7 % -> +2.7 % (A/B n=15 rounds, A/A floor 1.5 %): gate not met, stopped. The rest is spread over the table model's
  per-element and per-cell steps (each <= ~10 us). The big lever is sublayout_begin's 488-byte Layout copy per subtree
  (~50 us a frame, older than #64).
- Tools: tests/measure/layout_ab.{sh,py}; tests/measure/profile/pc_sampler.{c,py} (LD_PRELOAD sampler for host C
  benches, addr2line -i attribution, --lines for per-line).
- out/browser-m18.apk (versionCode 27, 0.18.0-m18, 4068823 B, sha256 078a3e65...; includes #65 and #66), checks 18/0,
  download page m18 verified, not published.

## #65 notes: bytecode cache writes off the JS thread (reports/js-engine/bytecode-cache.md, "#65")

- On a miss the JS thread copies the source into a bounded queue (32 scripts / 32 MB, drop when full, never wait); the
  cache's writer thread (nice 10, 4 MB stack) compiles it again in its own runtime (imports are empty stub modules),
  JS_WriteObjectWithSourceOffsets, checksum, temp file, rename, eviction. Lock never held across I/O or hashing.
  JS_WriteObject stayed off the JS thread because it was not cheap there: CodeMirror 28.7 ms of JS-thread write with
  only the file I/O moved (v1), +17.1 % first-visit vs no cache.
- Measured (A/B n=15/side, A/A floor): first visit vs no cache before +26.6 / +7.6 / +12.9 % (CodeMirror / Nuxt / sites),
  final +3.8 / +4.9 / -0.5 % with floors 5.3 / 4.2 / 3.3 (Nuxt over by 0.7: the writer's parallel compile on this
  2-vCPU VM; -0.2 % with the writer held until close). JS-thread cache work now 1-4 ms (the copy).
- Engine patch 3 (#65): function sources as offsets into the script, one refcounted shared copy on read. Decision with
  numbers: sites cache 14.49 -> 4.4-4.6 MB, second visit 198.1 -> 177.7 ms, toString unchanged (stripping would have
  printed user functions as [native code]). Cache format version 2.

## #64 notes: CSS table layout round (reports/conformance/wpt-tables.md)

- layout.c's table model: box tree from sibling ranges with anonymous rows/cells and anonymous (inline-)tables
  (CSS 2.1 17.2.1); inline-table, header/footer groups, captions outside the table box with caption-side;
  table-layout: fixed and <col>/<colgroup> widths; the collapsing border model (grid-line conflict resolution, half
  borders, lines painted by the table); empty-cells: hide; first-row baseline. Not done: rowspan, row height
  distribution from the table's height, cell baseline alignment, background layers, visibility: collapse.
- WPT css/CSS2/tables 92 -> 267 of 374; all css 5584 -> 5878 of 12494 (corpus 819e9fa). Cost: hackernews layout
  +5-7 % (per-cell overhead, kept), other sites within noise.
- out/browser-m17.apk (versionCode 26, 0.17.0-m17, 4048343 B, sha256 33bb32e1...), checks 18/0, download page m17
  verified, not published.

## #71 notes: macOS toolchain spike (reports/mac/toolchain.md, branch mac)

- Built on Linux with zig 0.17 only: links libSystem (zig's libSystem.tbd); AppKit, Foundation, CoreGraphics,
  CoreText and libobjc by dlopen/dlsym with our own declarations, Objective-C through objc_msgSend cast per
  call. Hand-written .tbd stubs also link (tested); kept dlopen because a missing symbol then prints its name
  instead of failing inside dyld on a machine we cannot test. Minimum macOS 11.0 (zig's default is 15.0).
- `scripts/build-macos.sh` -> out/mac/BrowserProbe.app (universal) + out/browser-mac-probe.zip; `scripts/macos-tool.py`
  replaces lipo/otool/codesign checks. arm64 gets the linker's ad-hoc signature (verified page by page); no bundle
  signature yet: the owner's checklist step 7 decides whether one is needed.
- Nothing has run. The probe's `--self-check` compares its 71 message casts with the runtime's type encodings on
  the Mac; the owner's checklist is reports/mac/run-checklist.md.
- Core feasibility: QuickJS-ng + src/c compile and link for arm64 macOS except two lines in script_cache.c
  (:39 unconditional <sys/syscall.h>, :219 st_mtim). Durability on macOS needs F_FULLFSYNC, not fsync.
## #70 notes: raster.c, the software renderer for the Windows skin (reports/windows/raster.md)

- src/c/raster.{h,c}: display list -> premultiplied BGRA (0xAARRGGBB words, a Win32 32-bpp DIB's layout). No OS call,
  no allocator call: all scratch is pushed into the caller's frame arena (RasterStats.scratch_bytes says how much, so
  the skin sizes its first chunk and resets with no malloc per frame). Text comes through a glyph callback (coverage
  mask per code point, size, face flags and a quarter-pixel pen offset), images through an image callback that
  returns image.c's own RGBA premultiplied pixels. Thread-free: no globals, so a skin may paint off its UI thread.
- Painting rules follow the phone's painter (PageView.java), not Java2D: snapped rect edges/clips/baselines/tile
  origins, anti-aliased rounded rects, ovals, paths and placeholders at their real coordinates, radii scaled to fit.
- One scanline rasterizer for every non-rect shape: signed-area accumulation per row (exact for one contour; where
  contours of opposite winding share a pixel, an approximation), ranges of touched cells per row and span fills in
  between, fill rule applied to the sum. Strokes are per-segment quads + joins + caps wound one way and filled
  non-zero in one pass (no seams, overlaps never darken twice). Curves flattened to 0.05 px.
- Format additions in layout.h, drawn by raster.c but NOT emitted by layout.c: DISPLAY_BORDER (per-side widths,
  colours, styles, elliptical radii) and DISPLAY_OPACITY / OPACITY_END (groups). Emitting them needs DisplayList.java
  and PageView to learn them first (DisplayList.parse throws on an unknown kind). Until then borders are 4 RECTs and
  CSS opacity is not painted (layout applies opacity only inside SVG).
- Hostile input (bug hunt m17 N1): every coordinate clamped to +-2^24 device px (NaN -> empty) before any int
  conversion; edges with a non-finite slope dropped; at most 2^19 points and 2^19 edges per shape (over it the shape
  is dropped and counted); cubics wholly outside the clip flatten to their chord; glyphs over 16384 device px skipped.
- Pixel diff against the Java2D reference (tests/raster-diff.sh; run.sh suite raster_diff on three fixtures): text and
  strokes are compared apart (different glyph rasterizers; Java2D's default stroke control moves strokes half a
  pixel), everything else must match within 16/255 for 99.99 % of pixels (Marlin's 8 sub-rows per pixel bound).
- Compiler note: gcc -O2 leaves the translucent span loop scalar (4.2 ns/px), clang -O2 vectorizes it (1.25 ns/px);
  the Windows and macOS builds are clang (zig cc), so clang's numbers are the ones that matter.
## #67: the core is C, the skin is thin (owner 2026-10-22; design written before code)

Goal: page-load orchestration, fetches, tabs, history, session and page store live in src/c, grouped by lifetime with
arenas like the rest of the core. A skin (Android today, Win32 next, the host test harness as the third) implements a
small platform interface and draws what the core presents. Nothing below is measured yet; numbers go next to each
decision as they land (PROGRESS.md "#67").

**Threads.** One core thread runs every core function (Browser, BrowserTab, PageLoad, JsTab, QuickJS): on Android the
existing JS thread. The skin owns that thread and calls `browser_run` on it; `browser_run` drains the inbox, advances
loads, runs due timers, lays out what a frame asked for, and returns ms until its next deadline (-1: none), which the
skin turns into its next call. Any thread may post into the inbox (`browser_post_*`, one mutex, two byte buffers
swapped on drain, so a post is a memcpy and steady state allocates nothing); a post returns 1 when the inbox was empty,
which is the poster's cue to schedule `browser_run`. Core-internal threads (image decode worker, file writer, the
script cache's writer) wake the core through `Platform.wake` instead, since they have no skin loop to return to.
Blocking waits exist in two places only, as today: module imports and synchronous XHR wait on the core thread for
their own fetch's events (other events stay queued in order).

**Platform interface** (src/c/platform.h; every function called on the core thread unless noted):
- `fetch_start(request)` / `fetch_cancel(id)`: ONE HTTP exchange. method, request-form URL, complete header lines
  (the core adds User-Agent, Accept, Accept-Language, Cookie, Sec-Fetch-*, Content-Type), body, read timeout. The
  platform follows no redirects and adds nothing but transport headers. Answers come back from any thread as
  `browser_post_fetch_complete(id, status, header lines, body)` (one post per request: a document, sheet, script or
  image is read whole, as today), or for streams (EventSource) `..._fetch_head`, `..._fetch_body` pieces and
  `..._fetch_end(id, error)`. Header lines carry every Set-Cookie and Location. Why one exchange: redirects, cookies,
  caps, charset and data: URLs are policy, and policy is the core's; TLS and sockets are the platform's because the
  NDK has no public TLS (HttpURLConnection stays on Android; WinHTTP or Schannel on Windows; plain sockets, http only,
  on the host).
- `wake()`: any thread; "call browser_run soon". Only core-internal threads use it.
- `request_frame()`: the next display refresh posts `browser_post_frame(time_ms)` once (Choreographer on Android).
  requestAnimationFrame, layout after DOM changes and IntersectionObserver ride on it, at most once per frame.
- Clock: `monotonic_ms()`, `wall_ms()` (function pointers so tests drive time; real skins pass the OS clocks).
- Fonts: `FontMetrics` handed over once at `browser_create` (the skin measures its fonts; layout.h format).
- Storage: `files_directory` and `cache_directory` paths at `browser_create`. The core does its own file I/O (POSIX
  today, the same few calls on Win32 later): session.bin, cookies.bin, pages/, scripts/ (bytecode cache), crash files.
  Writes go through one C writer thread (temp file, fsync, rename), so a navigation never waits on fsync.
- Output: `present(tab, display list, scroll instruction, page width)`, `chrome(snapshot)` (tab labels, active tab,
  URL, title, progress, status line, back/forward enabled; coalesced to one per `browser_run`), `console(tab, text)`
  (the active tab's whole console text, only while the skin says its panel is open), `field(...)` (focused form field
  for the platform's IME mirror: kind, text, caret, box; or none), `select(options)`, `download(name, type, bytes)`,
  `image_ready(tab, index, generation, premultiplied RGBA, size)` / `images_dropped(tab, indices)`.
- Platform services with a reason: `decode_image` for WebP and AVIF (image.c routes exactly these two; no C decoder
  exists for either: VP8/VP8L is ~3k lines to write, AV1 is a codec project; called on the C decode worker thread);
  `decode_text` for legacy multi-byte charsets (Shift_JIS, EUC-JP, GBK/GB18030, Big5, EUC-KR: their tables are hundreds
  of KB; UTF-8, UTF-16 and the single-byte charsets are decoded in C).
- Input in (posts, any thread): viewport (CSS width, height, scroll, density), tap (x, y, nearby href), typed URL,
  back, forward, reload, open/close/switch tab, field edit / enter / blur / option chosen, console line and panel open,
  search engine, clear cookies, pause (save session + cookies now).

**Lifetimes.** Browser = process (JsProcess, cookie jar, page store index, tab array, inbox, settings, writer thread).
BrowserTab = tab (history entries, title, console text with the "(xN)" collapse, JsTab, load generation, scroll). PageLoad
= page load: one arena for the request chain, response bytes, decoded UTF-8, sheet and script bodies and the fetch
table; the Document it parses moves to the tab's page at first paint (as today) and the arena dies when the load ends
(scripts run) or is superseded. Requests in flight carry (tab, generation, slot); a late answer for a dead load is
dropped by number, never by pointer.

**Formats kept byte for byte**: session.bin v3 (Session.java) and pages/*.page v1 (PageStore.java) are read and
written by C, so a phone updating from m18 keeps its tabs and stored pages; cookies.bin was already C's.

**Order of work** (each step green and committed): this design; the bench of the Java path (before numbers); platform.h
+ host platform in C + core skeleton; then URL rules, session, page store, fetch, page load, tabs/history/console,
script requests (fetch/XHR/EventSource, frames, modules, sync XHR), images, input and forms, host probe replacing
SiteProbe; then the Java skin (Browser.java: platform over HttpURLConnection, plain JDK so it runs on the host JVM)
and MainActivity as a view layer; then the host tools (WptRunner, Screenshot) on the skin; measurements; APK.

## #72 notes: bug hunt m17 part 1, crashes and stalls from page content (branch fix)

Findings from ~/projects/browser-review/bughunt-m17.md, each with a red test that failed first (PROGRESS.md "#72"
has the logs). The limits below are chosen so real pages never meet them; past them the page loses drawing detail,
never the process.

- **F20 background-image nesting**: `css_value_valid` rejects a background-image value with more than 32 open
  parentheses (VALUE_NESTING_LIMIT) after one linear scan, before `image_valid` recurses. Was: SIGSEGV at 5000
  levels on a 1 MB stack, multi-second stalls below it.
- **F17 + F9 collapsed table edges**: `grid->collapse` is set only once both edge arrays exist; a failed allocation
  leaves separate borders (layout_block) or drops the grid (the anonymous-table callers), as before for the latter.
  TABLE_EDGE_LIMIT = 2 x TABLE_CELL_LIMIT + TABLE_ROW_LIMIT + TABLE_COLUMN_LIMIT edges (what a dense table at the cell
  limit needs, ~1.8 MB); past it the table keeps separate borders. Frame arena (deterministic): 2000 rows x
  colspan=1000 reserved 134.7 MB, now 1.77 MB.
- **F10 + F16 SVG `<use>`**: at most SVG_INSTANCE_LIMIT (100 000) svg elements visited per layout pass, all svgs of
  the page together (Layout.svg_instances, carried back from nested layouts like `full`). `#id` references go through
  an id table built on the pass's first reference (Layout.svg_ids, frame arena), keeping the first element in node
  order, which is what the linear scan answered; F15 (detached/template ids, part 2) is untouched by design.
  Path count (deterministic): fan-out N = 60 drew 599 185 paths, now 49 164.
- **F11 ellipsis**: one forward pass summing the same advances measure() sums; the cut point is pinned by tests
  written against the old code.
- **F8 custom-property chains**: their own arena (StyleSet.custom_arena), replaced by each full restyle; a partial
  restyle turns full once the arena's pushes exceed 2 x the last full restyle's + 64 KB. Bytes (deterministic): 1000
  class toggles on <html> with 200 root customs grew the page arena 13.7 MB; now 10 KB (class strings) + 64 KB held
  by the chains. Cost, counted: +1 allocator call per first frame on pages with custom properties (the arena: wikipedia
  9 -> 10, kagi 7 -> 8, google-signin 11 -> 12; hackernews 2 and dotnet 9 unchanged) and 5.8-13.3 KB less page arena
  [logs/155209-c72-alloc-counts-sites.log, logs/155232-c72-arena-growth-sites.log]. A page that restyles with
  growing chains gets a full restyle every few partial ones: not measured beyond the first frame.
- **F14 innerHTML helper nodes**: the holder, context element and html root a fragment parse leaves are retired to
  Document.spare_nodes and handed out by the next document_add_node. 1000 sets: 4000 -> 1003 nodes.
- **Test hook**: test_layout links with `-Wl,--wrap=malloc` (run.sh, suite.sh) so a test can fail large mallocs
  (F17). RLIMIT_AS did not work for this: free heap inside the address space absorbed the allocation.
- **macOS**: tests/macos_compile.sh (run by tests/run.sh) compiles src/c/*.c except jni_*.c for aarch64-macos.11.0
  with -Werror; script_cache.c's syscall.h include is under __linux__, st_mtim reads st_mtimespec under __APPLE__
  (script_cache.c and page_store.c).
- **A/B, ab-measure shape** (tests/measure/layout_ab.sh: base af903d9 vs efb87a8, gcc -O2, rounds rotating A, B, A2;
  host under load from the other lanes, load 2.7-3.9; phone not measured). Real pages, 15 rounds x 21 first frames
  [logs/154820-c72-layout-ab-sites.log, verdict -verdict.log]: style+layout within noise on all five (hackernews -0.4 %,
  floor +-57.3 %; wikipedia +1.4 %, +-18.8 %; kagi -0.1 %, +-40.4 %; dotnet +1.8 %, +-42.1 %; google-signin -1.9 %,
  +-19.5 %). Display lists byte-identical to the base on 12 site fixtures (first frame, 412 px,
  logs/160018-c72-display-lists-base-vs-new.log). Pathological pages,
  15 rounds x 7 first frames [logs/155411-c72-layout-ab-patho.log, verdict -verdict.log], style+layout medians:
  svgfan (F10, N = 20) 217.9 -> 63.3 ms, faster by 70.9 % (floor +-23.9 %); icons (F16, 200 uses after 4000 rows)
  28.4 -> 7.2 ms, 74.6 % (+-13.8 %); ellipsis (F11, 10 KB word) 628.7 -> 0.11 ms, 100.0 % (+-21.9 %); collapse (F9,
  500 rows x colspan 1000) 134.8 -> 8.8 ms, 93.5 % (+-26.5 %); bgnest (F20, image-set x2000) 117.9 -> 0.28 ms, 99.8 %
  (+-12.4 %). The red tests' single-run timings (PROGRESS.md) are leads, these are the numbers.
## #67 status (2026-10-22): what landed against the design above

- **Files.** Core: src/c/browser.{h,c} (process: inbox, run loop, input, chrome, session), browser_internal.h,
  browser_fetch.c, browser_load.c, browser_tab.c, url.{h,c}, session.{h,c}, page_store.{h,c}, file_io.{h,c},
  text_decode.{h,c} + charsets.h (scripts/GenCharsets.java), platform.h. Skins: src/c/jni_browser.c +
  Browser.java (Android, also the host JVM), src/host/host_platform.{h,c} (C, the test harness). MainActivity.java
  2515 -> ~900 lines (views and Android services only); Page, PageScripts, Session, PageStore, Tab, Dom .java are gone
  (copies of the m18 shell in snapshots/c67/, and in git at ab1cfa3); JsEngine.java and jni_bridge.c keep only the error
  log, crash handlers and build info.
- **Changes from the design, and why.** The restored tab's first load runs in the first browser_run, not inside
  browser_create (Java stores the handle answers carry only after create returns: an answer before that was lost).
  Navigations that script, links and forms ask for go through the inbox (EVENT_TAB_NAVIGATE) instead of running
  inline: a navigation ends the page whose script is still on the stack, and every caller up that stack (a load showing
  its page, a timer, a tap) would hold a dead page. Image answers carry the image's generation from request time and
  are dropped when script changed the source meanwhile (found by WPT image-loading-lazy-data-url-to-https: the old
  data: URL's "broken" answer marked the new PNG broken; the same race existed in m18 on the phone, where decoding was
  async too; the m18 host runner decoded synchronously and never saw it). Tools-only hooks: BrowserConfig
  load_all_images (WPT loads every laid-out image, as its m18 runner did), browser_tab_busy, Browser.fixtureNetwork
  and Browser.recorder (saved-fixture network and fixture saving for host tools; never set in the app).
- **Platform services, with reasons.** TLS/HTTP: HttpURLConnection (the NDK has no public TLS). WebP and AVIF decoding:
  ImageDecoder, called from the core's decode worker thread (no C decoder exists here; VP8/VP8L is ~3k lines to write
  and AV1 is a codec project; image.c routes exactly these two, PNG/JPEG/GIF/BMP stay in C via stb). Legacy multi-byte
  charsets (Shift_JIS, EUC-JP, GBK/GB18030, Big5, EUC-KR, unknown labels): Java's Charset (tables are hundreds of KB);
  UTF-8, UTF-16 and 24 single-byte charsets are C. Fonts: measured by the skin once (PageView.measureFontMetrics).
  Frames: Choreographer. Everything else is C.
- **Tools.** tests/test_browser.c (C, host platform, loopback HTTP server written in the test), tests/site_probe.c
  (C twin of SiteProbe; Speedometer runs through it), tests/BrowserTest.java + DomTest.java + ShellTest.java (the Java
  skin half), tests/HostSkin.java (the skin WptRunner, Screenshot and SiteProbe use: they now load through the core).
  Fixtures are maps (tests/fixtures/loads/<name>.map, URL -> file); Screenshot saves new ones as <name>.<n>.bin + map.
  m18-only measurement scripts (first_paint, script_cache*, error_log_ab, the Java page-store/restore benches) refuse to
  run without the m18 classes and say to use a checkout of ab1cfa3.
- **Measured** (tests/measure/load_bench.{sh,py}, ab-measure method, logs/142334-c67-load-ab.log + .verdict.txt; host
  JVM, gcc -O2, 12 site fixtures, 15 rounds of A = m18 Java path / B = core behind Browser.java / A2 = A, VM under load
  3.5-5.8 from other lanes, phone not measured): first paint geomean B/A 0.702 [95 %: 0.660-0.769] against an A/A of
  1.025 [0.956-1.159]: faster by 30 %, every site B < A. Complete (scripts, load events, layout): 0.880 [0.820-0.962]
  against A/A 1.023 [0.955-1.157]: within noise. JNI transitions per load (settled): lower on 8 of 12 sites
  (example 35 -> 15, google-signin 82 -> 33, wikipedia-portal 46 -> 26), about even on the image-heavy ones (facebook
  150 -> 153, kagi 64 -> 65): per request the core costs fetchStart + postFetchComplete, the m18 per-script and per-poll
  calls are gone. Kept: the design's point is ownership (one C core for three skins), and it costs no speed here.
- out/browser-m19.apk (versionCode 28, 0.19.0-m19, 4224471 B, sha256 0d47db43...), checks 18/0, download page m19 verified,
  not published. Not run on a device. #77 merged raster (#70), mac (#71), fix (#72 at 4f4b4b0) and compat (#74) on top:
  out/browser-m20.apk (versionCode 29, 0.20.0-m20, 4228567 B, sha256 fe443c0a...; includes #72 up to efb87a8: F14 and the
  macOS compile check, suite macos_compile), checks 18/0, download page m20 verified, not published.
- **Known gaps.** The core thread blocks the UI thread while browser_create runs once per process (session read,
  prelude and module compile; host: a few ms, phone: not measured, hypothesis tens of ms). Parsing moved from a network
  thread to the core thread (it was off the JS thread in m18): a big page's parse now delays other tabs' scripts by its
  parse time (host wikipedia ~8 ms, NOTES m9). The session is written by the C writer thread at the end of a run that
  changed it, not on every UI event. Win32 needs file_io.c/page_store.c/host-style threads ported (POSIX calls today).
## #74 notes: Facebook login (m.facebook.com/unified/login_via/app) on m18, branch compat

Fixture: tests/fixtures/sites/facebook-login.* and tests/fixtures/loads/facebook-login.map, the logged-out page fetched
from this host (never the owner's URL); it reproduces all four errors of the owner's console at the same positions.

- **Interface objects (1).** A missing interface is a TypeError on `x instanceof window.Y`, which kills the whole script
  (facebook's bootloader scan died on DOMStringMap and never learnt what the HTML had already loaded). Added only
  interfaces whose objects exist here, so `'Y' in window` feature checks stay truthful: Window (the global's
  prototype), DOMStringMap (dataset), HTMLMediaElement, five legacy element interfaces, DOMTokenList,
  CSSStyleDeclaration, Location, History, Navigator, Screen, Performance, Storage, MediaQueryList, VisualViewport,
  DOMImplementation and fourteen Event subclasses. Constructors are lazy (built when named); prototypes exist from
  the first instance. Prelude A/B vs c3ca5e6 (tests/measure/prelude_ab.{sh,py}, 15 rounds A/B/A2, 21 navigations per
  process, host under load 4-6 from other lanes) [logs/143542-c74-prelude-ab-item1.log in the compat worktree]:
  navigate example.com -1.0 %, google-home +2.1 %, with a location+MutationObserver script -0.8 % / +1.5 %, all within
  noise (floors +-10.1 / +-9.4 / +-8.3 / +-4.2 %); page arena +64 KB reserved (one more chunk: 917504 -> 983040 B).
  Cost accepted: the chunk is reserved, not touched, and the alternative is pages dying on instanceof.
  Side effect on WPT: idlharness.js decides what to check by `'Window' in self`; before this every [Exposed=Window]
  check was skipped and some "must not exist" subtests passed vacuously. permission-element/camera/idlharness went
  15 -> 12 subtests for that reason (fast-expected.json updated, with two real improvements).
- **<style>.sheet (3).** WebBloks (the login UI) builds its styles with insertRule into a `<style data-styled>`; without
  a sheet it threw and nothing rendered. The sheet is a CSSStyleSheet (stylesheets.js) over the element's text; each
  change hands the whole text to C (style_set_element_sheet), at once, so getComputedStyle right after insertRule sees
  it. Quadratic in the rule count by design: facebook inserts 134 rules, 44 ms of insertRule in all on the host; a
  microtask-batched variant did not change the page's load time in a single run, because the cost is elsewhere: once
  styled, the page has 26 nested flex containers and one layout takes ~1.6 s here (layout.c's flex is exponential in
  row nesting depth; PROGRESS.md "#74" has the repro). Not here: <link>.sheet, document.styleSheets, CSSOM rule types.
- **8H9JaCQIU3P.js:71:4234 (2): no browser change.** The undefined value is not a DOM property: it is MViewport's module
  variable N (its cached document.body), assigned only in MViewport.init(), which nothing on this page or in its 24
  scripts calls. AddressBar.setupLoadListener (a pre_display_requires entry) adds a window load listener that calls
  MViewport.scrollToHeader, whose scry(N, ...) throws. Load waits for async scripts, so in a browser too the listener is
  in place before load fires; my inference (no Chrome here to check) is that Chrome throws the same error from that
  listener, and it is harmless: it is the last statement of a load handler. document.head, template.content and
  iframe.contentDocument exist here.
- **navigator.sendBeacon (4).** A fire-and-forget POST built in net.js on the same queue as fetch(): credentials
  included, the answer dropped, true when queued, false past keepalive's 64 KiB of beacon bodies in flight per page.
  Outliving the page is what every queued request already does here (drained right after the script returns, completed
  even if the page is gone); what is not done: pagehide/visibilitychange are not dispatched on navigation, so beacons
  that pages send from those handlers never get the chance. WPT url/failure.html lost 102 vacuous passes (sendBeacon
  used to throw "not a function"); it now throws exactly where our URL parser does. Prelude A/B: google-home within
  noise; example.com +4.5..+6.6 % in two runs, mechanism not found (no eager work added; bytecode +117 B).
- **What the login page does on the host after (1)-(4)** (reports/screens/c74/facebook-login-{before,after}.png): no
  error but (2)'s; WebBloks mounts its root and the DOM holds the whole form (email, password, Log in, Forgotten password,
  Create new account), laid out at sensible places. The picture is still white: layout.c paints every absolute box after
  the normal flow, relative boxes included in the flow, so an earlier absolute white panel covers the form, which sits in
  twenty position:relative flex boxes (CSS paints those in tree order with the absolute ones). And each layout of it
  takes ~0.9-1.6 s on the host (exponential nested row flex). Both are layout.c items of their own, with repros in
  PROGRESS.md "#74".

## #76 notes: Cloudflare managed challenge on sahibinden.com (branch compat)

Fixture: tests/fixtures/sites/sahibinden-challenge.* (the 403 "Just a moment..." page and its orchestrate script, fetched
once from this host). Rules kept: standard APIs only, no spoofing, nothing that targets the challenge's checks; the
diagnostic stubs used to find its requirements lived in a throwaway page copy under out/ and never in src/.

- **PerformanceObserver.** The challenge's first call that failed here (and, by its shape, the owner's "not a function"
  at <input>:3:62652 in an older build; inference) is `new PerformanceObserver(cb).observe({entryTypes: ['resource',
  'navigation']})`. Implemented per the Performance Timeline spec over the one entry this page timeline has, the
  navigation entry: supportedEntryTypes is ['navigation'] because there are no resource entries (fetches are timed by the
  shell, not recorded here), so a feature check reading supportedEntryTypes is told the truth.
- **What the challenge does now:** it runs without an error and answers "Browser not supported", on the host offline and
  live once through the app's load path, before it sends anything to Cloudflare. Its support gate wants dedicated Workers
  from blob: URLs and the Streams API (ReadableStream.prototype.pipeTo, hence WritableStream). Neither is cheap: a Worker is
  a second global scope with its own event loop (a separate QuickJS context at least), Streams are three interlocking
  interfaces; half of either would make feature checks lie. The owner's second error ("querySelector of undefined" at
  <input>:3:60460) did not occur with this build of the script.
- **What passing would likely depend on next** (inference, not tested; the gate stops before): after the gate the script
  makes its next request (seen offline as a 404) and, by the page's CSP frame-src and the script's own config naming
  challenges.cloudflare.com, probably a framed challenge with checks of its own.
  The server asks for UA client hints (critical-ch: Sec-CH-UA*) that we never send; Firefox and Safari do not send them
  either, so that alone should not reject a browser, but a Chrome User-Agent string from an engine that is not Blink, with
  no Sec-CH-UA headers and no navigator.userAgentData, is an inconsistency such checks are built to notice. Owner's call
  whether the User-Agent should keep claiming Chrome.

## #75: Streams, and fetch() bodies that stream (Kagi's fetch_stream setting)

- **What broke.** Kagi's k_serp.js `fetchStream` (kagi.com/asset/8de782a/js/k_serp.js, saved as
  tests/fixtures/sites/kagi-k_serp-8de782a.js) does `(await fetch(url)).body.getReader()` and decodes each piece with
  `TextDecoder.decode(value, {stream: true})`, splitting on "\0\n". net.js had no Response.body (and no ReadableStream at
  all): "cannot read property 'getReader' of undefined" on the phone. fetch() also went over the whole-answer request
  path, so even with a body stream nothing would have arrived before the end.
- **The request path.** fetch() now asks for a streamed request (native.net flag 2), the path EventSource already used:
  the core starts an OWNER_STREAM fetch (browser_tab.c poll_net), the platform posts head, body pieces and end, and JS
  gets netChunk(head) -> netChunk(piece)... -> netDone. The promise resolves at the head, as browsers do. A platform may
  still answer a streamed request whole (fixture networks): browser_fetch.c fetch_handle_event hands that to the owner
  as head, body, end, so page JS has one path. Accept is "*/*" for every script request now; EventSource sends its own
  text/event-stream header. Body pieces carry no header text (only the head does). XMLHttpRequest stays on the whole
  path (no progress events by piece; not asked for).
- **Who owns a piece, and for how long.** Every piece is a JS ArrayBuffer made in the page's heap, so it dies with the
  page like any other value. A response body is one record (net.js networkBody): pieces in arrival order until something
  takes them. Response.body is made on first ask (net.js bodyStream) as a ReadableStream with high-water mark 0 over a
  pull source (net.js networkStream): nothing is pulled until a read asks, and a pull moves exactly one piece from the
  record into the reader's hands, so a slow reader holds each piece once, never once in the record and again in the
  stream's queue. text()/json()/arrayBuffer() without .body never make a stream or a promise per piece: the record
  concatenates at the end (one copy, the price of a contiguous result). clone() tees.
- **What is not backpressure.** The network is not slowed down: the platform reads the answer as fast as the server sends
  (the Platform interface has no pause), so an unread body grows in the page heap. Browsers get this from the socket
  (they stop reading). A pause/resume pair on the platform would do it; not done, and not measured whether it matters
  (hypothesis: only for big downloads read slowly). The m18-era 5 MB cut does not apply to streamed requests (the Java
  and host stream paths read to the end); the whole path keeps it.
- **Streams themselves.** src/js/streams.js, a lazily read prelude module (the twelve interface names are lazy globals
  that become plain values once the module is read). The algorithms are the standard's, step for step and under its
  names; each object's state is a plain record behind a symbol slot, records point at records. Promise, then, resolve,
  reject and Reflect.apply are captured by the prelude before any page script runs (pages patch Promise.prototype.then;
  WPT checks that streams do not see it). Body bytes go from the reader to text()/json() by callback, never through a
  promise, so a then() planted on Object.prototype cannot intercept them. TextDecoder (blob.js) learned {stream: true}
  (an unfinished UTF-8 sequence waits for the next call), fatal, and UTF-16; TextDecoderStream decodes what TextDecoder
  does.
- **Left out.** Byte streams: ReadableByteStreamController, BYOB readers and requests (type: 'bytes' gets a default
  controller; getReader({mode: 'byob'}) is a TypeError; about 200 WPT subtests). Transferring streams with postMessage.
  Streams across realms (an iframe's stream used by its parent: each realm has its own module and slots). Legacy
  encodings in TextDecoder (documents decode them in C; script gets UTF-8 and UTF-16 only). Streaming uploads: a request
  body that is a stream needs duplex: 'half' and is read to the end before the request goes out. Headers guards other
  than 'immutable' (forbidden header names). response-consume-empty wants an empty FormData to be an empty body, while
  response-form-data and the HTML standard want "--boundary--": the standard wins.
- **Checked.** WPT streams + encoding/streams + fetch/api/response (corpus 819e9fa): baseline 0/127 tests, 71/1741
  subtests -> 92/127 tests, 1512/1821 subtests, 0 subtests that passed before failing now
  (reports/conformance/wpt-streams-{baseline,r1,r2,r3,r4}.md). 72 of those tests are in the WPT fast gate. Kagi:
  tests/kagi_stream/check.sh (a run.sh suite) serves Kagi's own script and a chunked stream cut inside a message and inside
  a UTF-8 character; the base JS fails both platforms with the phone's error, this tree passes both with the first message
  ~1250 ms before close (streamed, not buffered) and the aborted second stream rejecting with AbortError.
- **Measured** (ab-measure; host, VM under load 2-4 from other lanes; phone not measured). Prelude cost per page
  (tests/measure/prelude_ab.sh 3194081, 15 rounds A, B, A2, logs/171347-c75-prelude-ab.log): example.com navigate +0.4 %
  (A/A -2.1 %, floor +-9.3 %), google-home-tr +0.8 % (floor +-8.3 %): within noise. Page loads, the core at 3194081 vs
  this tree (tests/measure/load_bench.sh with A_KIND=core, 12 fixture sites, 15 rounds A, B, A2, 5 loads per site per
  process, logs/172234-c75-load-ab.log + .verdict.txt): first paint geomean B/A 1.011 [95 %: 0.856-1.253] against A/A
  0.964 [0.794-1.162]; complete 1.051 [0.865-1.277] against A/A 0.973 [0.790-1.174]: within noise. The min-based
  ratios lean the same way (first paint min-ratio geomean B/A 1.035 vs A/A 1.017; complete 1.029 vs 1.008): a cost of
  about 2 % may be there and this machine cannot resolve it; not chased. Kept: the feature is what Kagi needs, and
  nothing measured here is outside the floor. url/failure.html (two fetches of 230 KB JSON, then 1175 subtests), base
  JS vs this, 5 rounds (logs/165636-c75-url-failure-ab.log): wall medians A 36.2 s, B 31.0 s, A2 32.8 s: within noise.

## #78 notes: nested flex cost and paint order (the Facebook login rendered white)

- **Measures are remembered per pass** (layout.c MeasureKey/MeasureCache, subtree_layout). A row flex item was laid out
  four times by its container (max-content, min-content, cross size, final) and each of those laid its own items out four
  times: 4^depth (depth 10: 1398100 node visits, 644 ms; WebBloks' box shape at depth 12: 9.5 s, #74's repro). A nested
  layout with output off is now looked up by everything it reads that differs between two calls for one node (node,
  depth, min-content mode, position, width, forced width, containing height, collapsed-border halves, parent text style)
  and its height, right edge and baseline reused. Frame arena, released when the pass ends; at most 16 keys per node;
  atomic boxes are not cached (they read the parent's strut). Depth 20: 136 visits, 0.08 ms; depth 40: 256. Proof it
  changes no output: display list bytes and every node's box identical on all 18 site fixtures at 320/412/1024 px.
  Gate in test_layout.c test_nested_flex_linear: visits, not time.
- **Paint order** (layout.c PaintSegment, ClipRecord, paint_reorder): CSS 2.1 Appendix E for positioned boxes, z-index,
  opacity < 1 and translate. Per stacking context: its own box, negative z-index, the flow, z-index auto/0 in tree order,
  positive z-index; a positioned box with z-index auto is no context. Layout still writes in flow order with absolute and
  fixed boxes after the flow; a segment per out-of-order box records its byte range, made where the box sits in the tree
  (defer_box for absolute/fixed) so index order is tree order, and one copy at the end of the pass puts the list in
  order. A moved box keeps the overflow clips open around it (clip records kept at layout time are written again around
  it, sharing what consecutive boxes share). Absolute and fixed boxes paint outside every inherited clip and carry their
  containing block's clip in their own ops, as before. Floats inside a positioned box paint with that box. Fixed and
  sticky boxes are stacking contexts (as in browsers): an absolute box inside a fixed one now paints in the fixed layer
  (it scrolled away before), a fixed box in a fixed box folds into one layer.
- Proof and effect: every op survives (order-independent hash of the non-clip ops identical on all 60 fixture lists,
  clips and layers balanced, header counts right); WPT css/CSS2/{zindex,zorder,stacking-context,abspos,positioning} +
  css/css-position 458 -> 478, 0 newly failing (reports/conformance/wpt-c78-paint-order.md); the login fixture shows its
  form, and loads in 2.4 s instead of 9.5 s on the host (reports/screens/c78/).
- **Cost, measured** (ab-measure: tests/measure/layout_ab.sh, style_bench gcc -O2, A = main 3194081, B = this branch,
  15 rounds A/B/A2 x 21 runs, quiet host at load ~1.0, logs/192731-c78-layout-ab-final3.log + .verdict.txt):
  hackernews layout faster by 24.8 % (floor +-2.6 %; its table cells' measures are cached now), style+layout faster by
  16.6 % (+-4.0 %); wikipedia layout faster by 5.8 % (+-3.4 %), style+layout within noise; github layout slower by
  5.6 % (+-2.8 %), style+layout within noise (-0.1 %, +-1.1 %); kagi layout within noise (+0.7 %, +-0.9 %), style and
  style+layout +0.8 / +0.7 % over +-0.6 % floors although style.c is the same on both sides (my reading: code placement
  in the binary, not work). Phone not measured.
- Where github's 5.6 % goes: the paint reorder (the measure cache costs nothing there; variant split, logs/190244-c78-
  github-split-stylebench.log). Its first version copied the whole list into a fresh buffer: 186 us of page faults on a
  200 KB list in this harness. Now the pass plans the order as pieces of the old list and moves bytes in place, only
  from the first piece that moves, with a scratch copy of the moving pieces except the largest (github: 61 KB aside of
  199 KB; a list where nothing moves is not touched): ~90 us left on github, ~12 us on wikipedia. Kept: the remaining
  cost is moving the bytes of pages whose boxes do move, and the alternative is painting them in the wrong order.
- z-index applies to flex items, positioned or not (Layout.flex_item). WPT all of css/ (12494 tests, A = main 3194081,
  B = this tree with flex-item z-index; logs/173522-c78-wpt-css-all.log, logs/182839-c78-wpt-css-all-new2.log):
  5882 -> 6008 passed, 128 newly passing, 2 newly failing, both read: CSS2/margin-padding-clear/margin-collapse-004
  passed because test and reference were painted the same wrong way (the reference's relative z-index:-1 box now paints
  under the text as it should; the test's later block pulled over the text by a negative margin still paints over it,
  the steps 3/5 gap below); cascade-import-dynamic-002 fails alone on main too (3 of 3 runs each side), passes or fails
  in full runs by order: not this change.
- Not modelled: inside one context, block backgrounds paint in tree order with the inline content, not all before it
  (CSS steps 3 and 5); an absolute child of a flex container is deferred before the container's items (it sorts before
  items that precede it); a float whose formatting root is outside a z-index
  context but whose box is inside it paints with the nearest positioned box only; hit testing does not follow paint
  order (a pass of its own, the deepest line item wins). Found, not fixed: min-width: 0 is stored like the initial value
  (LENGTH_FIXED 0), so a flex item with min-width: 0 still gets the content-based minimum (WebBloks sets it on every box;
  read in layout_flex, not run against a browser); the login's inputs draw the native fill and border over their
  floating labels although they carry an inline background: transparent.

## #73 notes: bug hunt m17 part 2, wrong results (branch fix)

From ~/projects/browser-review/bughunt-m17.md, each with a red test that failed first (PROGRESS.md "#73").

- **structuredClone (F1-F4, F19)**: the walk holds each source object until it ends (its address is the memory's
  key). "Ordinary object" is the QuickJS class id (JS_CLASS_OBJECT, read off a probe per call: the ids are internal
  to quickjs.c), not "prototype is Object.prototype": class instances and Object.create(...) clone as Objects, boxed
  Number/String/Boolean stay boxed (BigInt objects still throw). The prelude's own interfaces are ordinary objects to
  the engine, so it records their prototypes (native.platformPrototype from lazy(), interfacePrototype() and every
  native.module factory's exported constructors; JsPage.platform_prototypes) and an object with one on its chain is a
  DataCloneError, as a platform object is: WPT /url/historical caught the version without this. A gap: an instance
  whose interface was never built or exported (none known) clones as a plain object. The walk reads and builds
  through 24 intrinsics taken in js_web_install before any page script (JsPage.clone_intrinsics): Map/Set forEach,
  set/add, Date getTime, RegExp/DataView constructors and getters, the error constructors, the boxed valueOfs.
  Error name/message are read with Get, as the standard reads them. Measured cost: page creation (prelude_bench, C
  at 87eae30 vs the fix, A/B/A2, 15 rounds, host under load) within noise, floors +-7.7 to +-12.5 %
  [logs/163943-c73-clone-page-create-ab*.log]; JsPage grows by 24 JSValues (384 B).
- **EventSource (F5-F7)**: a whole answer from netDone goes through the first piece's header check even when
  empty; a CR ending a piece is a line end and an LF opening the next piece is skipped; one leading U+FEFF is dropped.
  **F22**: a frame's cancel record removes its route.
- **F13 flex**: CSS Flexbox 9.7's freeze-and-redistribute loop, except that flex factors summing below 1 still take
  all of the free space (the standard gives them that fraction; changing it moves other layouts, not done here).
- **F15 SVG references**: "#id" resolves in the document's tree, then each shadow root's (template content skipped),
  first in tree order; removed elements and template content no longer answer.
- **F18 ellipsis**: past an inline-block the mark takes the block's face, size (strut) and colour
  (Layout.ellipsis_color). An image wraps to its own line under nowrap (add_atom), so it never reaches this.
- **F21 / F12 script cache**: a write that finds no directory makes it once more; the writer signals `idle` whenever
  the job in hand ends and pause_writer signals it too. No failed-write counter was added.
- **Test helpers**: tests/suite.sh builds script_cache as a JS suite; the web_globals EventSource tests drain queued
  requests (take_one returns 0 when two are queued).
- **WPT**: url/ and css/css-flexbox/ (the touched directories in the pinned sparse checkout) before 87eae30 and after
  97c8716: newly passing 0, newly failing 0 [logs/*-c73-wpt-diff.log]. The F13 loop moved no flexbox WPT result.

## #68: the Windows exe, a thin Win32 skin (design and status, 2026-10-22)

- **Shape.** out/browser-<number>.exe, one file: the core (src/c), QuickJS, raster.c and the skin (src/win32: main,
  platform, text; ~2700 lines), the prelude's JS embedded as data and a manifest as the one resource. Built by
  scripts/build-windows.sh with zig cc -target x86_64-windows-gnu (mingw-w64 headers, winpthreads linked in). Imports
  only KERNEL32, USER32, GDI32, WINHTTP, bcrypt and the Universal CRT's api sets (scripts/check-windows.sh), so it needs
  Windows 10 (the UCRT ships with it; 7/8.1 need the UCRT update). 2.9 MB stripped at -O2.
- **Threads** as platform.h has them: the UI thread owns the window, input and painting; the core thread owns the
  Browser and every Platform callback (it never touches the window: it copies what it shows into App's shared fields
  under an SRW lock and posts MESSAGE_SHOW); one thread per HTTP exchange. browser_run's deadline and the frame request
  (at most every 16 ms) are the core thread's wait timeout; posts set an auto-reset event.
- **Drawing.** Everything on screen is raster.c into one top-down 32-bpp DIB section, then BitBlt: the page with the
  active tab's last display list, and the chrome (tab strip, back/forward/reload, URL bar, console panel, a <select>'s
  options) as a display list the skin builds in layout.h's format, with its hit regions kept beside it. One painter and
  one glyph source for both, no native controls (the owner's default). Scale = the window's DPI / 96, per-monitor v2.
- **Text.** GDI: the advance table layout measures with comes from Segoe UI / Consolas at a 2048 px em
  (GetCharABCWidthsFloatW), and glyph coverage from GetGlyphOutlineW (GGO_GRAY8, 65 levels scaled to 255), cached per
  code point, face and pixel size. raster.c moves the pen by the table's advance times the size, not GDI's hinted
  whole-pixel advance, so drawn text stays on the lines layout broke. A code point the face lacks comes from the first
  fallback font that has it (Segoe UI Symbol, Microsoft YaHei, Yu Gothic, Malgun Gothic, Nirmala UI...).
- **Network.** WinHTTP (the OS's TLS), synchronous, one exchange per thread: redirects and cookies disabled (the core's
  policy), transparent gzip/deflate, HTTP/2 where the system has it, TLS 1.2/1.3, automatic proxy. Streams post head,
  pieces and end; a cancel closes the request handle, which makes the blocked WinHTTP call return. Every request ends
  with one complete or end, cancelled ones too: the core keeps a cancelled request's slot until its platform says it is
  over.
- **Files.** %LOCALAPPDATA%\Browser (session, cookies, pages) and \cache (bytecode, engine id = a hash of the sources,
  as on Android). The manifest makes UTF-8 the process code page (Windows 10 1903+), so the core's narrow paths work
  with a non-ASCII user name. Crash files: an unhandled-exception filter calls error_log_write_crash_file.
- **The core's part** (src/c/os.h, os_windows.c): the few calls POSIX and Windows spell differently; Windows' real
  functions live in os_windows.c, the one core file that includes windows.h. tests/windows_compile.sh (a run.sh suite)
  compiles src/c and src/win32 for Windows with -Werror, as macos_compile does for the Mac.
- **Not done, with reasons.** Running it: Wine is 163-252 MB to download and 0.9-1.4 GB installed (apt-get -s), over the
  owner's ~100 MB line, so the item waits for a yes (the command is in PROGRESS "#68"). WebP and AVIF stay broken
  (decode_image is NULL: Windows has no built-in WebP decoder before the Store extension; WIC would do it where present).
  Emoji and other code points past the BMP are not drawn (GetGlyphOutlineW takes one UTF-16 unit; colour emoji need
  DirectWrite). The pen's quarter-pixel offset is dropped (GDI draws on whole pixels). Pages get no key events from the
  skin (the core has no key post yet: shortcuts like GitHub's "s" do nothing), no text selection or find, no IME
  composition shown inline (committed text arrives as WM_CHAR, so IME input works without the underline). Downloads
  are saved to %USERPROFILE%\Downloads silently. Not measured: anything on Windows; raster.c's numbers are #70's.
- **Found on the way, not fixed here.** Browser.java's stream path posts no end for a cancelled request (and its whole
  path posts nothing when cancelled before it starts): the core then keeps that fetch slot (FetchSlot + 4 KB arena) for
  the process lifetime. #75 made cancels common (fetch abort, Kagi aborting the previous search's stream). The fix is
  one line per path (post end/complete with an error when cancelled); platform.h should say every request ends with one.
  (Fixed in #81, below; it was every path, not only these two, and one line per path was not enough on OpenJDK.)

## #81: every request ends once, cancelled ones too (2026-10-22)

- **The rule** (src/c/platform.h, at PlatformRequest): every request ends with exactly one browser_post_fetch_complete or
  browser_post_fetch_end, cancelled ones included (with an error nobody reads). fetch_cancel asks the exchange to stop;
  it is not an answer, may come after the answer (then it does nothing) or before the exchange began. The core frees a
  slot only on that answer (browser_fetch.c fetch_handle_event, OWNER_NONE branch), so a platform that skips it keeps
  the slot for the process lifetime. Why not have the core free the slot at the cancel: the platform may still post
  pieces under that id, and the id comes back to a new request once the slot's 16-bit serial wraps; a slot that waits
  for its answer can never be talking to two requests.
- **What leaked, since m19** (Browser.java at 125f7f5): exchange() posted nothing for a cancelled request on every path:
  before the thread started, the stream's end, the whole answer, the failure. Cancels come from fetch() abort and
  EventSource.close (browser_tab.c poll_net), a navigation (browser_load.c load_cancel_all: document, sheets, scripts,
  frames), the next page's first paint (tab_reset_images), a tab closing (tab_destroy: images, fetch/XHR, streams) and
  a timed-out blocking fetch. Since #75 (m21, m22) every Kagi search after the first adds one. Per slot: FetchSlot 200 B
  + a 4136 B arena chunk (malloc_usable_size, x86_64 host, out/c81/slot_size.c), more if its arena held a POST body.
- **Browser.java now**: one Exchange record per request (stream flag, `answered`, `cancelled`, the connection) from
  fetchStart until the answer, replacing the `open` map and the `cancelled` id set (which kept an id forever when the
  cancel came after the answer, and would have dropped the next request to get that id). fetchCancel removes the record
  and answers at once through the inbox, then asks disconnect(); the exchange's final post happens only if it wins
  `answered`; later pieces carry an id the core already ended and are dropped by number. Why answer at the cancel and
  not when the thread stops: on OpenJDK, HttpURLConnection.disconnect() from another thread waits for the lock the
  reader holds while blocked in a socket read (thread dump, out/c81/jstack.txt), so a silent stream would hold the slot
  until the 300 s stream timeout; the first fix (thread posts with an error) stayed red, 36 of 48 slots. On Android the
  HttpURLConnection is OkHttp-based and its disconnect() is said to close the socket: not checked on a device, and the
  fix does not depend on it (only how long the fetch thread lingers does).
- **Host C platform now**: the 64-id cancel ring (past 64 cancels every id overwrote entry 0) is the list of jobs in
  flight; a cancel marks the job and shutdown()s its socket, a job cancelled before connecting never connects, cancelled
  jobs end with "IOException: Canceled" (never with a partial body as a success). site_probe's Kagi check loaded in
  1529 ms instead of 11529 ms: the aborted silent stream had held the host until the test server's 10 s.
- **Win32**: already one answer on every path (win32_platform.c fetch_main, "done:"), cancel closes the WinHTTP handle.
  Suspicion, no test (no Wine): fetch_main stores job->request with a plain write and then reads job->cancelled, while
  platform_fetch_cancel writes cancelled and then swaps request; the plain store can sit in the store buffer, both sides
  miss, and the cancel does not stop the transfer (the request still ends once, when the server stops). Storing the
  handle with InterlockedExchangePointer would close it.
- **The slot table is bounded**: FETCH_SLOT_LIMIT 0xFFFF (browser_internal.h; the id keeps the index in 16 bits), made
  on demand and never freed, about 286 MB at the limit (65535 x the per-slot bytes above; arithmetic, not measured).
  With this fix the limit means 65535 requests in flight at once, and every platform here runs one thread per request
  (Java cached pool, one pthread on the host, CreateThread on Win32), so threads run out first: not measured. What a
  page sees with the table full (test_browser slot_table_full_cases, limit lowered to 4 by four held streams): fetch()
  rejects "TypeError: Failed to fetch: out of memory", XHR fires error with status 0, an inserted script and an Image
  fire error; a navigation pushes history and shows the new URL, then stays loading (progress 0.05, empty title, no
  console line) until a later navigation once slots are free (start_network drops the load but leaves tab->loading
  set). Not fixed: unreachable without a leak now.
- **Measured**: nothing about speed (no speed claim made; the change adds one map entry per request in Java, a list
  insert under the existing lock on the host). Counts (one run each, the tests' own output): BrowserTest made 36 slots in
  round one and none more in round two, 0 in use after each; before the fix 93 of 93 stayed in use and round two made 93
  more [logs/210007-c81-browsertest-red.log, logs/211016-c81-browser-suites-rerun.log]. test_browser: 60 slots after
  both rounds, 0 in use; before, 34 of 60 in use and round two made 61 more [logs/205721-c81-test-browser-red.log,
  logs/211016-c81-browser-suites-rerun.log]. Own-turn aborts the server never saw (cancelled before the exchange):
  Java 20 of 24 fetches and 24 of 24 EventSources, host C 24 of 24 and 24 of 24 in that run (it varies with thread
  start-up).

## #82 notes: compat (#76) merged; the sahibinden.com challenge after the merge

- The merge added only JS (prelude.js PerformanceObserver and the PerformanceEntry > PerformanceResourceTiming >
  PerformanceNavigationTiming chain) and tests; nothing in #75's streams/net.js or #81's platform code needed porting.
- On the saved challenge fixture the merged tree raises no error and the page refuses with "browser not supported".
  Observed (diagnostic page copy under out/c82/diag, not in the tree): the script reads PerformanceObserver, then Worker,
  then shows the refusal; it never reaches ReadableStream now that #75 provides it. So dedicated Workers from blob: URLs
  are the one standard API between us and the challenge's next step (#76 showed, with stubs, that the gate passes once
  Worker and pipeTo exist). Whether anything after that gate passes is untested.
- The owner's m24 wording ("PerformanceNavigationTiming is not defined", "querySelector of undefined") does not
  reproduce on the fixture even with m24's JS: there it dies earlier, on `new PerformanceObserver` at 2:9263. Inference:
  the orchestrate script is re-obfuscated per ray and the owner's copy names PerformanceNavigationTiming as a global; the
  merged tree defines it. If the querySelector error recurs on m25, a fresh fixture fetched then is the way to find it.

## #83: dedicated Web Workers (owner said yes 2026-10-23; design written before code)

Why now: Cloudflare's managed challenge (sahibinden.com, #76/#82) reads `Worker` first and refuses the browser without
it; dedicated workers from blob: URLs are the one standard API between us and its next step. Scope: dedicated workers
only (classic and module, from same-origin http(s), blob: and data: URLs). No SharedWorker, ServiceWorker,
SharedArrayBuffer: `'SharedWorker' in self` stays false, and SharedArrayBuffer leaves the page and worker globals
(without cross-origin isolation browsers do not expose it; a page that sees it would expect to share it).

**Lifetimes and owners.**
- *Worker thread* (one per worker): owns its Arena, its QuickJS runtime and context allocated in that arena (as a page
  does: the thread ends in one arena_destroy, no JS_FreeRuntime), its timers, its importScripts/module fetch waits.
  QuickJS runtimes are single-threaded; nothing in it is touched by another thread.
- *Mailbox* (malloc'd, shared, two references: the page's handle and the thread): one mutex and condvar, two byte
  queues (to the worker, to the page) of records, the `terminating` and `closing` flags. The last side to let go frees
  it. Records own their bytes (malloc), never point into either heap.
- *Page handle* (JsWorker, in the owning page's arena: the top page or the frame that called `new Worker`): id, realm
  id, mailbox reference. The page dies -> every handle sets `terminating`, signals, drops its reference; the page does
  not wait for the thread (a navigation never blocks on a worker). terminate() does the same at once.
- *Process* (JsProcess): counts live worker threads; js_process_destroy waits for that count to reach 0 before
  freeing the prelude/module bytecode the threads read. Progress is guaranteed by the worker's interrupt handler (it
  stops JS when `terminating` is set) and by every wait in the thread waking on the condvar.

**Threads.** The worker thread runs a loop: wait (condvar, timeout = next timer) -> take its records -> run each as a
task (message, network answer) -> due timers -> microtasks after each. The page side runs on the core thread only:
records for the page are taken in `js_tab_poll_workers` (core thread) when the process's `wake` callback (set by
browser.c to an inbox post, EVENT_WORKER) says a worker posted. Threads are pthreads (Android, the host and Win32 via
winpthreads, as os.h says), 4 MB stack, QuickJS stack limit 3 MB, JS heap limit 64 MB per worker.

**Messages.** structuredClone becomes StructuredSerialize + StructuredDeserialize through bytes (js_web.c): one walk
writes a tagged byte record of the value in the source realm, a second builds it in the target realm with that realm's
intrinsics (taken before page or worker script runs, as #72 F19 requires). The same two functions serve
structuredClone, worker.postMessage and self.postMessage. Transfer: ArrayBuffers (copied into the record, the source
detached: same observable result as a move, one memcpy). MessagePort and stream transfer: DataCloneError, said so.
A record that cannot be deserialized on the other side fires messageerror there.

**Network.** A worker's fetch/XHR/EventSource/importScripts/module imports go through the core like the page's: the
worker posts a request record; the core thread moves it into the owning page's request list with a route (request id
-> worker realm, worker's own id), poll_net starts it with the page as the site; deliver_net finds the route and
forwards the answer (whole or piece by piece) into the worker's mailbox. Cookies, redirects, CORS checks: as for the
page. Synchronous needs (importScripts, sync XHR, module imports, the worker script itself for http(s) URLs) wait on
the worker thread's own condvar for that one answer; other records keep their order.

**Scripts.** blob: URLs are read in the page (its object-URL registry) and data: URLs decoded there; their bytes go
with the start record. http(s) URLs: same origin as the page only; the worker thread fetches its script. Classic
scripts run as global code named by their URL; module workers compile as modules (imports resolved against the
script URL, fetched through the worker's blocking path). Errors: a script that fails to load fires a plain `error`
Event at the Worker; an uncaught exception fires ErrorEvent at the worker global first and, if not cancelled, at the
Worker object in the page (message, filename, lineno, colno), and if that is not cancelled it is reported to the
console and error log as an uncaught error from the worker's URL.

**Global scope** (src/js/workerscope.js, a prelude module, evaluated per worker): DedicatedWorkerGlobalScope >
WorkerGlobalScope > EventTarget prototypes on the global; self, name, location (WorkerLocation), navigator
(WorkerNavigator from the environment JSON), postMessage/close, onmessage/onmessageerror/onerror, importScripts,
timers (C), queueMicrotask, structuredClone, atob/btoa, crypto.getRandomValues/randomUUID, performance (now,
timeOrigin), console (lines go to the page's console), reportError, Event/EventTarget/MessageEvent/ErrorEvent in JS,
and the prelude's own modules for fetch/XHR/EventSource/Headers/Request/Response/AbortController (net.js), streams,
Blob/File/TextEncoder/TextDecoder/URL.createObjectURL (blob.js), URL (url.js), Intl. The page side (src/js/worker.js,
read on first use of `Worker`) is the Worker interface: an EventTarget with postMessage, terminate and the three
handler properties. A page that never names Worker pays one lazy global.

**Bounds.** At most 16 live workers per tab: the 17th Worker object is made but its worker never starts; it fires
`error` and the console says why (a thread and a heap each; the phone has 2-8 cores and a few GB).

## #83 status (2026-10-23): what landed against the design above

- **Files.** src/c/js_worker.c (mailbox, worker thread, its natives, the owners: a page on the core thread or a parent
  worker on its own), src/js/workerscope.js (the worker's global scope), src/js/worker.js (the Worker interface, read
  into a page or a worker on first use), js_web.c (StructuredSerialize/Deserialize replacing the one-walk clone; CloneRealm
  per realm), browser.c (EVENT_WORKER: a worker's wake polls the tabs' workers), js_seam.c (a page's or frame's end
  tells its workers; the process waits for its threads), url.js (a blob: URL's origin is its path's).
- **Changes from the design, and why.**
  - *Nested workers* went in (a worker's own `new Worker`): the design had them out. WPT counts ~14 tests on them and
    `'Worker' in self` is a feature check libraries make. A child wakes its parent's thread (the parent's mailbox, held
    by reference until the child ends); its requests go up as the parent's own under the parent's ids and their answers
    come back down by a map (ForwardedRequest); children end with their parent. Threads in the process are capped at
    64 for nested starts (a chain or tree stops there); a page's own are 16 per tab as designed.
  - *Parse errors* of the worker's script are a plain `error` Event at the Worker (as for a load failure), runtime
    errors an ErrorEvent (HTML "run a worker"; WPT dedicated-worker-*-parse-error tests). The console says why.
  - *Error propagation*: an error neither the worker's global nor the Worker object cancelled is fired at the owner's
    global (window.onerror now gets the five-argument form for ErrorEvents, js_dom.c handler_listener) and only then
    logged. Cancellation is read after a microtask checkpoint (a promise reaction in the listener may cancel it).
  - *navigator.cookieEnabled* is true (it was hard-coded false since m6, before the cookie jar existed; Cloudflare's
    challenge stops at "JavaScript and cookies are required" on it).
  - Workers get string timer handlers (the page still takes functions only), requestAnimationFrame (a 16 ms timer: no
    display here), User Timing marks/measures.
- **Structured serialization.** One implementation for structuredClone and both postMessage directions: a tagged byte
  record written in the source realm (getters all run before anything is built, as the standard's two steps have it)
  and read in the target realm with intrinsics taken before any script ran. Added on the way: boxed BigInt,
  DOMException, ArrayBuffer transfer (bytes copied into the record, source detached), structuredClone's transfer option.
  Byte order is the host's (the bytes never leave the process). A frame's context has no DOMException global
  (QuickJS-ng adds it to a runtime's first context only), so a DOMException does not clone in a frame.
- **Measured** (ab-measure; host, gcc -O2 / clang -O2; a second lane's load bench ran on this 2-core VM during part of
  both runs, load 1.6-2.2; phone not measured). Page loads, the core at m25 (6e48e12) vs this tree, workers unused
  (tests/measure/load_bench.sh A_KIND=core, 12 fixture sites, 15 rounds of A, B, A2, 5 loads per site per process)
  [logs/114206-c83-load-ab.log, .verdict.txt]: first paint geomean B/A 1.001 [95 %: 0.973-1.039] against A/A 0.976 [0.953-1.011]; complete
  1.002 [0.967-1.038] against A/A 0.991 [0.957-1.020]: within noise; every site within its floor (hackernews complete's
  floor is over 20 %). Prelude per page (tests/measure/prelude_ab.sh 6e48e12, 15 rounds) [logs/121212-c83-prelude-ab.log]: navigate +0.2 % (floor
  +-6.9 %) and +1.3 % (floor +-63.8 %), within noise; the "touched" rows (a script reading location and making a
  MutationObserver) +8.8 % and +12.7 % with floors of +-47 % and +-44 %, within noise, but their min ratios lean the
  same way (+11.6 %, +11.8 %). A rerun rotating base, new and new-without-the-SharedArrayBuffer-delete (12 rounds, no
  A/A) [logs/121331-c83-prelude-touched-variants.log]: touched +5.3 % / +8.0 % (mins +3.4 % / +1.5 %) for new,
  +5.1 % / +1.9 % without the delete: not that line, and not resolved on this machine under load (what the touched
  path runs that changed: url.js's longer origin accessor, nothing on the observers side). Decision: kept; the
  page-load A/B the gate asks for shows no cost outside its floor. Not measured: structuredClone's speed through bytes
  vs the old one-walk clone (no claim either way); anything on a phone or on Windows.
- **Checked.** tests/test_js_workers.c (50 cases, JS layer, blob: workers: messages, transfer, terminate/close,
  errors, timers, console, scope shape, limits, nested), tests/test_browser.c worker_cases (17, core + loopback:
  http/data:/module scripts, importScripts, fetch with cookies, sync XHR, EventSource and streamed bodies, nested
  requests through the parent, load failures), BrowserTest worker_through_java_platform (the phone's platform code).
  ASan+UBSan and ThreadSanitizer runs of js_workers clean. WPT workers/ (819e9fa): baseline 1 of 252 tests, 3 subtests ->
  159 tests, 558 subtests in four rounds, 0 newly failing (reports/conformance/wpt-workers-{baseline,r1..r4}.md); 60 of
  them in the fast gate. Worker variants of streams/fetch/url/xhr/dom/encoding: 136 of 247 (their window twins 131).
- **Left out, with reasons.** MessagePort and stream transfer to or from a worker (DataCloneError): ports entangled
  across threads need a channel object both runtimes can reach and delivery in both event loops; not cheap (WPT: 6
  tests). SharedWorker, ServiceWorker, SharedArrayBuffer (by design; SharedArrayBuffer left the page global too, Atomics
  stays). Blob/File cloning (the prelude's Blob is a JS object here, so it is a DataCloneError; browsers clone Blobs).
  A page's object URLs are not readable from its workers (each realm keeps its own registry; a worker's own blob: URLs
  work in importScripts). No CORS check on module imports and no CSP (worker-src), as for the page. Worker script URLs
  with a non-UTF-8 document encoding (WPT encodings/003). unhandledrejection events in workers (the console gets the
  line, no event fires). A worker inside a long native call (one huge JSON.parse) is interrupted only when it returns.
- **Challenge (sahibinden.com).** Offline, the day-old fixture now passes the Worker gate and the cookie check and stops
  at "device clock is wrong" (its issue time is 20 h old). Live, once: the 403 page, the orchestrate script, Turnstile's
  api.js from challenges.cloudflare.com, the flow POST (200), the URL rewritten to ?__cf_chl_rt_tk=..., then "Performing
  security verification" with no console error and no further request for the 10 s watched: Turnstile's iframe is never
  requested (queued as #87).

## #84: about: pages, views of the core's own state (owner approved 2026-10-23)

What each answers (the owner's list; about:about shows the same):

| page | answers |
|---|---|
| about:dom | What is in the page's document, and which computed style did each element get? (a `<details>` tree, two levels open; `#N` roots it at node N; element/text counts match the page's own `getElementsByTagName('*')`) |
| about:layout | Where did layout put each box, and how big is it? (one row per laid-out element, x,y and w×h at the width the tab was laid out at, plus a scaled wireframe of every box) |
| about:displaylist | What exactly is drawn, in paint order: kind, rect, clip (the intersection of the open CLIP_PUSHes), colour, text/href/image? |
| about:memory | Which arenas hold how much, per lifetime (process, tab, page, page load, request), and the most each ever held? Plus decoded image pixels outside the arenas and the process's resident set |
| about:fetch | Which requests are in flight or cancelled (owner, tab, age, method, URL), how many were started, how many body bytes came in? |
| about:scriptcache | How often the bytecode cache hits and misses, what waits for the writer thread, which files are on disk (URL, sizes, most recently used first)? |
| about:workers | Which Web Workers the pages started: state (running, terminating, let go), name, URL, age, records queued each way; worker threads alive in the process (nested ones counted, not listed) |
| about:timing | Where the inspected page's load time went (navigation to first paint, to scripts done; request waiting and receiving) and what the engine has counted (layout passes, node visits, posts, platform calls, presents); the BROWSER_TIMING phase split in profiling builds |
| about:log | What went wrong, newest first: uncaught errors, console.error, missing web APIs, network and HTTP failures, parse limits (the error log ring) |
| about:about | Which pages there are, which tab they look at, and every tab to pick from |

- **Where they come from.** An about: URL is a navigation like any other (history, session, the URL bar, back and
  reload), but load_navigate hands it to start_about before the stored-copy and network paths: no request, no platform
  call. about_page (src/c/browser_about.c) writes the HTML into the PageLoad arena, where a response body would be,
  and the normal parse -> show path renders it with the page's own cascade and layout: each page is an engine test too.
  One C function per page walks one structure into a table. No scripts; every byte that came from a web page goes
  through one escaping writer. Caps: 4 MB of HTML, 3000 rows per page (a link continues where the page stopped), 24
  nested levels in about:dom (deeper: a link rooting the tree there).
- **Which tab.** `?tab=N`, else the tab active before the about: page's own (Browser.previous_tab, set when a tab opens
  or is switched to), else the tab itself: then the page it inspects is the one it is replacing, which is still shown
  while the HTML is made. The URL gets tab= filled in, so reload and back look at the same tab. Typed and posted
  about: URLs are addresses (url.c about_typed); links from one about: page to another are followed; a web page's
  about: link is still refused (url_resolve takes http(s) only), so no site can send anyone here.
- **Only looking.** Geometry comes from a layout pass of the inspected document into the about: page's own load arena
  at the width the tab was last laid out at, so style_compute finds nothing stale and the tab's next layout draws what
  it drew before. The inspected title is read in place (document_title would take a block from the inspected page's
  arena). Proved by tests/test_about.c: the inspected display list is byte-identical before and after all ten pages,
  the page arenas hand out not one more byte, the DOM count is unchanged. Workers are read from the page side only
  (handle and mailbox, under the mailbox lock): a worker's arena and heap belong to its thread.
- **What it added to the normal path** (the cost when no about: page is open): a 6-byte compare per navigation
  (url_is_about), a compare per arena_reset (Arena.high_water_bytes: reset arenas would otherwise show only their idle
  size), two counter adds per fetch answer (BrowserCounters.fetch_bytes, fetch_cancelled), four clock stores per page
  load (BrowserTab.navigation_started_ms, shown_*), one store per tab switch (previous_tab), and four fields copied when
  a Worker starts. No allocation.
- **Measured, no about: page open** (tests/measure/load_bench.sh, A = c10c1d5 without these hooks, B = the branch,
  A2 = A; 15 rounds x 5 loads x 12 site fixtures, host under load from other lanes, phone not measured;
  logs/112446-c84-load-ab.log + .verdict.txt): first paint geomean B/A 0.960 [95 %: 0.925-1.012] against the A/A
  floor 0.960 [0.931-1.007]; complete 0.969 [0.918-1.015] against 0.971 [0.931-1.006]. Within noise: no cost shows
  above a floor of about 4-7 % on the geomean, 5.9-17.4 % per site (hackernews and dotnet first paint had floors over
  20 % and say nothing). Kept: the hooks cost nothing measurable, and the pages cost only when opened.
- **What opening one costs** (host, -O1 test build, HN fixture as the inspected page; not measured on the phone):
  about:dom 215 KB of HTML in 3 ms, about:displaylist about 10 700 display items of its own for HN's 752. The pages are as big as
  what they show: a 3000-row cap keeps a big page's dom or displaylist under a few MB of HTML.

## #87: Cloudflare Turnstile on sahibinden.com (2026-10-23)

Rules kept (#76's): standard APIs only, no spoofing, no faking Chrome, nothing aimed at the challenge's checks; two live
runs; diagnostic copies under out/c87, never in the tree. What stopped the widget, in the order it showed, each a standard
behaviour we lacked:
- **Iframes in shadow trees never loaded.** api.js puts its iframe in a closed shadow root; only an iframe inserted by
  itself into the light tree got a frame (js_dom.c insert_node), and every frame check asked for light-tree ancestry. Now
  connect_subtree runs HTML's insertion steps for the shadow-including inclusive descendants of what was inserted (one
  walk: pending scripts as before, every iframe attached once connected), and js_seam.c's frame checks use
  document_is_connected. Scripts inserted into shadow trees still do not run (unchanged, not needed here).
- **window.postMessage did not say who sent it.** api.js takes a frame's message only when isTrusted and from a
  challenges.cloudflare.com origin (and from the iframe's window). Ours was a script-made event with the receiver's own
  origin and window. A C function runs in its own realm in QuickJS, so the caller was unknowable; a QuickJS browser patch
  adds JS_GetIncumbentRealm(ctx, skip) (the realm of the innermost bytecode function after skipping n; the prelude's
  postMessage calls the natives directly, skip 1 is its caller). postMessage now follows HTML: clone from the caller's
  realm into the receiver's, '/', '*' or a URL origin (parsed without a base: a relative one is a SyntaxError), checked
  when the task runs, a trusted MessageEvent with the caller's origin and window. Consequence seen in WPT: transferring a
  ReadableStream through window.postMessage now throws DataCloneError (stream transfer is not implemented, #75), where
  the object used to be handed over by reference: streams/transferable/reason.html 21 -> 2 subtests, readable-stream.html
  8 -> 0 (fast gate expectation lowered with that reason).
- **document.scripts, document.styleSheets** (and the other named collections, <link>.sheet) were missing: api.js reads
  both lengths when the widget asks for its parameters. Snapshots, not live; a linked sheet's rules are not readable here.
- **Where it stands.** Live (run 2, before the last two fixes): 403 page, orchestrate script, api.js, the flow POST, the
  widget iframe (200, ~271 KB), its first message accepted, then api.js threw on document.scripts. Offline after the
  fixes (the harness evals parent.postMessage in the widget frame's realm): api.js answers with extraParams and execute;
  what Cloudflare's frame document does next is untested (no third live run). If it then refuses, the likely inputs are
  the ones #76 named (a Chrome User-Agent from a non-Blink engine, no client hints) or the frame's own checks:
  inference, not tested.

## #85: every user action is a command; the URL bar is its palette (owner approved 2026-10-23)

- **One table.** src/c/browser_commands.c: each row is a name, a one-line description, an argument kind (none, required
  text, optional text, a tab id) and the function that runs it. 29 rows: navigate, back, forward, reload, stop, tab.new,
  tab.close, tab.switch, tab.next, tab.previous, tab.reopen, find, url.focus, palette.open, console.toggle, log.export,
  cookies.clear, cache.clear, search.engine, and about.<page> for each of the 10 about: pages. Skins post names
  (browser_post_command, one EVENT_COMMAND in the inbox); the old per-action posts (typed, back, forward, reload,
  tab_open/close/switch, search_engine, clear_cookies) are gone from browser.h, so a skin that wants an action has no
  other way in. browser_post_navigate stays for tools (a URL, no search). The per-site toggles (JS, images) are not rows
  yet: they land with #86's config keys, not as stubs.
- **Rows only a skin can do** (url.focus, palette.open, console.toggle, log.export) run in the core like any other and
  come back through a new Platform.command(name, argument) on the core thread. One path for keys, buttons and the
  palette; the host platform records them, so the end-to-end test sees them. Two uses fall out: tab.new with no address
  asks the skin for its URL field, and a row that needs text run without it (Ctrl+F: find) opens the palette with
  "> find " typed. log.export builds the part of the report every platform shares (recent navigations, the error ring,
  the custom engine's URL redacted as ErrorReport.redact does) and hands it over as the argument: Windows saves it to
  Downloads; Android keeps its own richer export (device, APK hash, crash file, build-variant timing, the pgo profile).
- **Bindings are data, and checked.** Windows: src/win32/win32_bindings.h (keys with exact modifiers, chrome buttons,
  the rows it carries out), no windows.h so the host test compiles it. Android: Browser.Commands constants; the host
  test reads them from the source. Both skins are scanned for a literal name passed to the post call. Bindings: Ctrl+L/F6
  url.focus, Ctrl+T tab.new, Ctrl+Shift+T tab.reopen, Ctrl+W tab.close, Ctrl+(Shift+)Tab tab.next/previous, Ctrl+R/F5
  reload (the button is stop while loading), F12 console.toggle, Alt+Left/Right back/forward, Ctrl+Shift+P palette.open,
  Ctrl+F find. Android: the bottom bar (back, long-press forward, console), the tab strip (switch, close, +), swipes
  (tab.switch by id: no wrap, as before), the URL field's long-press menu (engines, reload, stop, find, reopen, all
  commands, clear cookies, clear cache), the console's Log button.
- **Palette.** browser_palette(text) is pure and thread-safe: the skin calls it on every edit and draws the rows (Win32:
  our renderer, a dropdown under the URL field with Up/Down; Android: a list above the bottom bar). '>' lists commands
  filtered by the word after it, the rest of the line being the argument; "about:" lists the pages; anything else is an
  address and lists nothing. Ranking: the best subsequence placement (a small DP; names are short), +8 at the name's
  start, +6 after a '.', +4 for adjacent characters, -1 per character skipped; ties go to the shorter name, then the
  table's order; an empty query keeps the table's order. Enter takes the highlighted row; with none, an address
  navigates, '>' with no match does nothing. Picking an about: page opens it in a new tab inspecting the current one
  (typing a full about: URL that matches no page still navigates in place, as before).
- **Behaviour that changed.** stop before the new document shows puts the tab's history back on the page still shown
  (the pushed entry is dropped; title and URL bar follow), so back, the URL bar and the page agree (load_navigate keeps
  stop_index/stop_pushed for it). tab.reopen brings back the URL a closed tab showed, not its history (10 kept, URLs up
  to 2047 bytes). find counts matches in drawn text only and scrolls to the top of the box holding the match; no
  highlight yet, the status line says "Match 2 of 5". cache.clear deletes the compiled-script cache (queue dropped, the
  file in hand waited for) and the saved pages (writer flushed first); neither skin keeps an HTTP cache. The Android
  URL field no longer has its text replaced by chrome updates while it is being edited (a page loading meanwhile used to
  overwrite what was being typed).
- **Not measured, no claim:** the cost of the palette per keystroke (about 30 rows through a DP of at most 64x64 per row;
  expected to be well under a millisecond, but not timed) and anything on a phone or on Windows.

## #86: one config tree, per-site features, the User-Agent (owner approved 2026-10-23; design written before code)

**What exists.** The only settings today are the search engine and its custom template, inside session.bin v3 next to
the tabs. The page store has no index file (the directory listing is its index, #67), so it has nothing to migrate; its
files must come through untouched. The User-Agent is one string per process from the skin (Chrome's, #76 left whether to
keep claiming Chrome to the owner), and navigator.userAgent repeats it from the process-wide environment JSON.

**File.** files_directory/config.txt, UTF-8, one entry per line, so `grep javascript config.txt` shows every place
JavaScript is set:

    config 1
    # comment lines start with '#'; blank lines are ignored
    global search.engine custom
    global search.template https://kagi.com/search?token=...&q=%s
    site example.com javascript off
    site m.example.com images on

A line is `<scope> [<target>] <key> <value>`: scope global (no target), site (a host, lowercase), tab (a tab id; held in
memory, never written: tab ids are not stable across restarts and a tab entry dies with its tab). The value is the rest
of the line, trimmed, so values may hold spaces and '#'; comments are whole lines only. `config <n>` comes first: a
newer version is refused (never half-read), older versions get migrated by code when there are any.

**Keys** are rows of one C table (src/c/config.c): name, type (on/off, one of a list, text), default, the scopes it may
appear in, one line of description. An unknown key, a key in a scope it does not allow, or a bad value fails the whole
parse with "line N: ..." (never carried along silently). First keys: search.engine (global), search.template (global;
a secret: never in the error log or an about: page), javascript, images, workers, script.cache (global/site/tab), ua
(global/site/tab; honest or chrome).

**Resolution**, fixed: tab > site > global > the table's default. A site entry is looked up by the exact host first,
then by its registrable domain (cookie_registrable_domain): the more specific entry wins, so `site example.com
javascript off` covers every subdomain and `site m.example.com javascript on` can still make an exception. (The brief's
order lists "registrable domain, then exact host"; read the other way a subdomain exception could not be written, so
this is my reading, flagged for the owner.) Shipped defaults (src/c/config_shipped.c, the same text format, with each
entry's reason as a comment above it) are the layer under the user's file: a user entry for the same scope, target and
key replaces the shipped one; only the user's entries are written back.

**Lifetimes.** A tree generation is one arena holding its entries and strings, and a reference count. The Browser holds
the current generation; an edit (a command, a migration) builds a whole new generation from the current one plus the
change and swaps it in; a failed parse leaves the current one in place and returns the message. Readers hold a
snapshot: a page load takes one when its navigation starts and every decision of that load (UA for each redirect hop,
whether to make a JS context, request images, allow workers, use the script cache) comes from it; the tab keeps the
snapshot its shown page was loaded under, so a toggle applies from the next load of that page (the site commands reload
the tab for that reason). A generation is freed when it is no longer current and no reader holds it. Core thread only:
no locks.

**Migration.** session.bin v4 drops the search engine and template; the reader still takes v1-v3, and when config.txt
does not exist yet, their engine and template become global entries of the user's tree, written to config.txt at once
(before the next session write, which no longer carries them). Tabs, history and consoles are carried as before;
cookies.bin and pages/ are not touched. A config.txt that fails to parse at start is renamed config.bad (as with
session.bad) and the error logged, so a later save never overwrites what the user wrote. Red test: a profile written by
m24's own code (4a9ef7e's session.c, cookie.c, page_store.c, built by tests/make-m24-profile.sh) round-trips: tabs,
history, scroll, consoles, the engine and template, stored pages served, cookies sent; pages and cookies.bin
byte-identical after two starts.

**Per-site features that are gone, not flagged.**
- javascript off: the page gets no QuickJS runtime or context at all (a scriptless JsPage: document and URL only),
  scripts are not requested, inline scripts and event handler attributes never compile, iframes stay empty (frames
  need the prelude). Taps still follow links and submit forms through the C defaults; the console says JavaScript is
  off. Workers and the script cache follow (no scripts).
- images off: no image requests at all (the pump never asks), images lay out as their placeholders.
- workers off: `Worker` is not defined in the page (`'Worker' in window` is false), and the native start refuses, so no
  thread can be made from that page even by a script that kept a reference.
- script.cache off: that page's scripts compile without the cache: no read, no write queued.
- ua: chrome (today's string) or honest (our own product token, Mobile kept): the User-Agent header of every request of
  the load and navigator.userAgent/appVersion/vendor in that page and its workers agree.

**Commands** (#85's table): site.javascript, site.images, site.workers, site.scriptcache (toggle for the active tab's
site, then reload), site.ua (honest, chrome or default), config.set (one line in the file's grammar: the way to set any
key, tab scope included).

**User-Agent policy: measure first.** Every saved site fixture (tests/fixtures/loads/*.map, through site_probe: shows
client-side sniffing, the responses are recorded) and a handful of live sites (through the Java SiteProbe, one load per
UA each: shows what servers do) with the Chrome UA and the honest one; per site: status, bytes, title, display-list
size, console errors. Default: honest, unless a site breaks; each site that breaks gets `site <host> ua chrome` in the
shipped defaults with the reason above it. The table goes into this section and the result.

### #86 User-Agent measurement (2026-10-23) and the default it decided

Ours, as measured: `Mozilla/5.0 (Android 16; Mobile) Browser/0.32` (Android skin: Browser.honestUserAgent, the APK's
versionName after "Browser/"; Windows: `Mozilla/5.0 (Windows NT 10.0; Win64; x64) Browser/<label>`, not measured).
Chrome's: today's `... AppleWebKit/537.36 (KHTML, like Gecko) Chrome/153.0.0.0 Mobile Safari/537.36`.

**Saved sites** (tests/measure/ua-compare.sh fixtures: site_probe, fixtures only, 3 s after load, 412 px;
logs/144708-86-ua-fixtures.log). The answers are recorded, so only what pages' scripts do with the UA could differ.
All 15 (dotnet, example, facebook-login, facebook, github, google-home, google-signin, hackernews, kagi-home, kagi,
kagi-serp, marginalia, sahibinden-challenge, wikipedia, wikipedia-portal): same title, final URL, display-list bytes,
error lines and fetch count under both, except facebook's list (2456 vs 2408 B), which a rerun shows varies run to run
under either UA (chrome 2408, 2408; honest 2408, 2456): timing, not the UA.

**Live pages** (tests/measure/ua-compare.sh live: UaProbe, Browser.java's HttpURLConnection, one load per UA, fresh
profile per UA, 3 s after load; logs/145153-86-ua-live-2.log, the earlier run logs/144806-86-ua-live.log counted errors
across pages and is not used for them; Google search logs/145546-86-ua-live-google-search.log):

| page | Chrome's UA | ours |
|---|---|---|
| www.google.com | 200, 86 items, text same | 200, 80 items (86 in run 1), text same |
| google.com/search?q=web+browser | 429 "unusual traffic" | 429 "unusual traffic" (this VM's address; NOTES "Google's 429") |
| html.duckduckgo.com/html/?q=browser | 200, 294 items, results | 200, 294 items, same results |
| en.m.wikipedia.org/wiki/Web_browser | 200, 377 items | 200, 377 items |
| github.com | 200, 2095 items, 13 errors | 200, 2095 items, 13 errors |
| news.ycombinator.com | 200, 749 items | 200, 751 items (front page moved) |
| www.sahibinden.com | 403 Cloudflare check | 403 Cloudflare check (by way of /cs/checkLoading) |
| m.facebook.com | 302 to ?wtsid=..., login page, 117 items | 200 login page directly, 124 items |
| www.youtube.com | m.youtube.com, 64 items (80 in run 1) | m.youtube.com, 64 items, same text |
| www.bbc.com/news | 200, 783 items | 200, 796 items (stories moved) |
| www.reddit.com | 200 after its js_challenge, feed, "Open App" | 200 after its js_challenge, feed, "Log In" header variant |
| kagi.com | 200, 447 items | 200, 447 items |
| x.com | 200, login page, 97 items | 200, login page, 97 items |

No page that worked with Chrome's UA broke with ours (my reading of the table: the differences are run-to-run content
and facebook/sahibinden taking a different redirect to the same page). So `ua` defaults to honest and the shipped
defaults carry no `site ... ua chrome` line yet (src/c/config_shipped.c says where one goes and how its reason is
written). Not measured: the phone itself, Windows' string, pages behind a login, the Cloudflare check passing with
either (it passes with neither here).

### #86 status: what landed against the design above

- **Files.** src/c/config.{h,c} (key table, grammar, generations, resolution), src/c/config_shipped.c (the shipped
  layer), session.{h,c} (version 4), browser.c (config_load/use/save, the migration, browser_config_edit,
  browser_decide_page, browser_page_user_agent, per-UA navigator JSON), browser_load.c (PageLoad.config, the parse and
  show decisions), browser_fetch.c (user_agent_for), browser_tab.c (images), browser_commands.c (site.*, config.set),
  js_seam (JsPageFeatures; a page without JavaScript has runtime == context == NULL), js_web.c (Worker deleted when
  off; the page's navigator JSON), js_worker.c (refusal; a worker's navigator is its page's), html_tree.c (the scripting
  flag), style.c (noscript shown in a document parsed without scripting), both skins (honest UA strings; Android menu
  items for the JavaScript and image toggles).
- **Changes from the design, and why.** Site entries resolve user before shipped at each step (user host, user domain,
  shipped host, shipped domain): a shipped guess for www.x.com must not beat the user's own word for x.com. The user's
  entry for a slot the shipped text also sets sits beside it rather than replacing it, so removing it ("default")
  uncovers the shipped one again. Toggling a site switch back to what the site would get anyway removes the entry
  instead of writing a second line that says the same. Frames follow the tab's page for every feature (they share its
  JavaScript runtime), so a frame from a site with JavaScript off still runs scripts inside a page that has them.
- **JavaScript off is a parse without the scripting flag too.** html_parse_without_scripting: <noscript> is markup (in
  head through the "in head noscript" insertion mode), and style shows it; html5lib's 27 #script-off tree cases, skipped
  until now, run with it (tests/html5lib.py).
- **Not done.** No about:config page (config.set and the file are the way in; the palette lists the commands). The
  per-site UA on Windows was not measured. Tab entries are not saved with the session (a tab's id changes on restore).

### #86 page-load A/B (ab-measure)

tests/measure/load_bench.sh A_KIND=core BEFORE_REV=5028396 (A = main before #86, B = 861b92a: the config tree, the
per-site decisions at load start and show, a UA lookup per request; B's library was built before the scripting-flag
commit 943c962, which is not in this measurement), 12 site fixtures, 15 rounds of A, B, A2, 5 loads per site per
process after a warm-up, both sides the same compiler at -O2 and the same JVM; host load 0.45-1.4, this worker's own
suites ran during rounds 1-2, phone not measured [logs/150308-86-load-ab.log, logs/150308-86-load-ab.verdict.txt].
- First paint geomean B/A **1.006 [95 %: 0.995, 1.016]** against the A/A floor **0.999 [0.989, 1.009]**; complete
  **1.007 [1.001, 1.015]** against **1.004 [0.993, 1.017]**: within noise. All 24 site rows within noise (floors
  ±0.7 % to ±10.7 %).
- Decision: kept; the gate (config lookup within noise) is met. My reading, not measured further: complete's interval
  just excludes 1.000, so a cost under about 1.5 % on the slowest metric is not ruled out by this run; the per-request
  lookup is one linear pass over a few dozen entries plus a registrable-domain scan.

## #89: video, part 1 of the YouTube goal: the platform-free media core (owner 2026-10-23; design written before code)

Owner: "make youtube work, it should be able to open videos". Part 1 is everything that does not need a real codec:
the media elements, our own demuxers, Media Source Extensions, the clock and the decoder seam, proved on the host
with a fake decoder. Real decoders on Android (MediaCodec) and Windows (Media Foundation) are later items: until they
land, their platforms report no decoders, canPlayType answers "" and MediaSource.isTypeSupported false there, and a
<video> on the phone shows its poster or a black box. Said in the notes page of the release too.

**Files.** src/c/media.h (types shared by the demuxers, the store and the player), media_mp4.c (ISO BMFF), media_webm.c
(EBML/Matroska/WebM), media.c (players: the element's state machine, the clock, decoder feeding; track buffers; MSE),
media_fake.c (the fake decoder and audio sink, platform-free: the host platform, the C test suites and the Java skin in
tools mode all use it), src/js/media.js (a prelude module read on first use: the IDL of HTMLMediaElement,
HTMLVideoElement, HTMLAudioElement/Audio, MediaError, TimeRanges, MediaSource, SourceBuffer, SourceBufferList), and the
hooks in layout.c (the <video> box and the VIDEO item), raster.c (drawing it), DisplayList.java/PageView.java (knowing
the kind), browser_about.c (about:media), platform.h, the host platform and both skins.

**Lifetimes and owners.**
- *Process* (JsProcess): the Platform pointer the media calls go through (js_process_set_platform), the codec-support
  answers (cached per codec string), the next surface id. Core thread only.
- *Page* (the top JsPage): one MediaPlayer per media element that ever loaded, as a fixed-size record in the page
  arena (node, realm, states, clock anchors); one MediaSourceState per MediaSource and one SourceBufferState per
  SourceBuffer, also records in the page arena. Frames' players are listed on the top page with their realm, and die
  with their frame.
- *Media resource* (from the load algorithm's start to the next load, or the page's end): the bytes the player holds
  beside the arena: a progressive file's bytes, each track buffer's sample records and sample bytes, the decoded-frame
  queue, the PCM ring; and the platform handles: decoders, the audio sink, the skin's surface. Grown with realloc,
  one allocation per buffer (about ten per resource), and given back in one step: media_resource_end frees the
  buffers, closes the decoders and the sink and tells the skin the surface is gone. Not in the page arena for the
  reason image pixels are not (image.h): eviction and remove() must give memory back while the page lives, and an
  arena block never is. The page's end walks its players once and ends each resource (js_seam page end, beside
  "tell the workers"), so no byte outlives the page; a frame's end does the same for its own players.
- A failed allocation is never a value: the append that needed it throws QuotaExceededError (MSE), the progressive
  load ends in MEDIA_ERR_NETWORK, a decoded frame that cannot be queued is dropped and counted.

**Demuxers** (both parse untrusted bytes; every size is checked against what is left before it is read; depth,
counts and sizes are capped; fuzzed under ASan). Output is the same for both: track configs (kind, RFC 6381 codec
string derived from the config record, the record's bytes for the decoder, width/height, rate/channels, timescale,
duration) and coded frames (track, pts/dts/duration in microseconds, keyframe, offset and length in the input).
- ISO BMFF: ftyp/styp/sidx/free/skip/emsg/uuid skipped; moov (mvhd, trak: tkhd, mdia: mdhd, hdlr, minf/stbl: stsd
  with avc1/avc3 (avcC), hvc1/hev1 (hvcC), av01 (av1C), vp08/vp09 (vpcC), mp4a (esds -> AudioSpecificConfig), Opus
  (dOps), encv/enca refused as encrypted; stts, ctts v0/v1, stsc, stsz/stz2, stco/co64, stss; edts/elst: one empty
  edit plus one media edit, or one media edit, applied as a shift), mvex/trex defaults; moof (mfhd, traf: tfhd with
  every optional field and default-base-is-moof, tfdt v0/v1, trun with every optional field), mdat. Progressive mp4
  (moov sample tables, moov before or after mdat) and fragmented mp4 (moof + mdat pairs) both.
- WebM/Matroska: EBML header (DocType webm or matroska), Segment (known or unknown size), SeekHead and Tags skipped,
  Info (TimecodeScale, Duration), Tracks (TrackEntry: number, type, CodecID V_VP8/V_VP9/V_AV1/V_MPEG4/ISO/AVC,
  A_OPUS/A_VORBIS/A_AAC, CodecPrivate, DefaultDuration, CodecDelay, SeekPreRoll, Video pixel size, Audio rate and
  channels; ContentEncodings refused: encrypted or compressed tracks), Cluster (known or unknown size: an unknown
  one ends at the next top-level id) with Timecode, SimpleBlock and BlockGroup (Block, BlockDuration, ReferenceBlock),
  all three lacings, Cues (CueTime, CueTrack, CueClusterPosition, kept as a table). A frame with no duration gets
  BlockDuration, else DefaultDuration, else (Opus) the packet's own duration from its TOC byte, else the gap to the
  track's next frame.
- Limits: a box/element over 256 MB is refused; 16 tracks; 4 M samples per track; nesting 16 deep; a frame of more
  than 16 MB is refused.

**Track buffers.** Per track: an array of sample records {pts, dts, duration (us), offset, size, keyframe} in decode
order, and the bytes they point into. MSE track buffers own their bytes (one growing buffer per track, compacted when
frames are removed: removal is rare and in bulk, so a memmove beats a chunk allocator); a progressive file's track
buffers point into the file's bytes (no copy; a sample is usable once the download has passed its end). Buffered
ranges are the union of [pts, pts + duration) over the samples, sorted by pts on demand and cached until the track
buffer changes; neighbours closer than the track's largest frame duration are merged (a gap smaller than one frame
is not a gap a player could wait on).

**Media Source Extensions** (per the MSE spec; JS in media.js keeps the IDL and validation, C does the parsing and
the coded frame algorithms). appendBuffer copies the bytes into the SourceBuffer's input buffer and queues the append
task; the task runs the segment parser loop (init segments give the tracks, media segments give coded frames) and
coded frame processing for each frame as the spec has it: timestampOffset, sequence/segments mode with the group
start/end timestamps, appendWindow (frames outside are dropped and the track needs a random access point again),
discontinuity detection (a decode-time step back, or forward by more than twice the last frame's duration), overlap
removal against the highest end timestamp, dependent frames removed up to the next random access point, duration
growth. remove(start, end) runs range removal; abort() resets the parser state. Eviction runs before an append when
the SourceBuffer would pass its cap: frames before currentTime minus 10 s go first (whole GOPs), then frames after
currentTime plus 30 s from the end; still over: QuotaExceededError. **Memory cap, stated:** 48 MB of sample bytes per
SourceBuffer holding video, 8 MB per audio-only one (Chrome's desktop numbers are 150 / 12 MB; a phone has less), and
a progressive file of at most 64 MB (part 1 reads a file whole; range requests come with YouTube's own player
traffic later). MediaSource: readyState, duration, endOfStream (with "network"/"decode" errors), sourceopen/
sourceended/sourceclose, addSourceBuffer/removeSourceBuffer, setLiveSeekableRange. isTypeSupported and canPlayType
parse the MIME type and its codecs parameter in C: the container must be one we demux (video/mp4, audio/mp4,
video/webm, audio/webm), each codec string must be well formed for its family, and the platform must say it decodes
it (Platform.media_supports): honest per platform.

**Platform seam** (platform.h; core thread; a pull model: decoders on MediaCodec and Media Foundation are queues the
caller drains, and pulling means a flush is exact: nothing decoded before it is ever seen after it):
- `media_supports(codec)`: 1 when the platform decodes that RFC 6381 codec string.
- `decoder_open(config)` -> handle (0: cannot); `decoder_feed(handle, sample)` -> 0 taken, 1 full (try after the next
  output), -1 broken (MEDIA_ERR_DECODE); `decoder_output(handle, output)` -> 1 one output (valid until the next call on
  that decoder), 0 none yet, -1 broken; `decoder_flush(handle)` (a seek); `decoder_close(handle)`. Video output is BGRA
  pixels or a platform surface handle; audio output is interleaved float PCM. A platform that decodes on its own
  threads calls `wake` when output is ready.
- `audio_open(rate, channels)` -> sink; `audio_write(sink, pcm, frames)` -> frames taken; `audio_position(sink)` ->
  frames played since open (the clock); `audio_pause`, `audio_flush`, `audio_close`. Volume and mute are applied in C
  to the PCM before it is written (one rule for every platform; a change is heard after the sink's buffer, ~100 ms).
- Output: `video_frame(tab, surface, bgra, width, height, stride, handle)`: the newest frame for a surface; the skin
  keeps one per surface and draws it wherever the display list's VIDEO items name it; NULL and 0: the surface is gone.
- The host platform plugs media_fake.c: a decoder for every codec family we demux that answers each sample at once
  with a solid frame (its shade follows the timestamp, so a screenshot shows motion) or silence of the sample's
  duration, and a sink whose position is the platform clock's time since play, capped at what was written (an
  underrun stops the clock as a real sink's does). Browser.java plugs nothing (the phone has no decoder yet) unless the
  tools-only BrowserConfig.fake_media is set (WPT, SiteProbe): then jni_browser.c plugs media_fake.c too.

**Player and clock.** The media element's state lives in C (MediaPlayer), so it plays with JavaScript off too and
about:media can read it: networkState, readyState, paused, ended, seeking, the official playback position, duration,
volume/muted, rates, loop, autoplay, preload, the error, currentSrc. The load algorithm and resource selection (src
attribute, else <source> children in order, each checked with canPlayType before fetching), the ready-state ladder
and its events (loadstart, durationchange, loadedmetadata, loadeddata, canplay, canplaythrough, playing, waiting,
timeupdate every 250 ms while playing, pause, play, seeking, seeked, ended, emptied, abort, error, progress, suspend,
ratechange, volumechange, resize) are queued as media element tasks in a per-page queue run by js_tab_run_timers,
dispatched through js_dom_dispatch on the element; play() promises are created in media.js and settled by internal
tasks from the same queue, so their order against the events is the spec's. readyState follows the buffered
*compressed* data at the current position (HAVE_ENOUGH_DATA: 3 s buffered ahead, or to the end of the media), not
decoded frames: what MSE players poll is the buffered state. **Autoplay policy:** autoplay and play() start only
when muted, or after a user gesture on the page (a tap delivered to it); otherwise play() rejects with
NotAllowedError and autoplay does nothing. The owner can widen this later with a config key.
- **Clock:** with an audio track playing at rate 1, the audio sink drives it: media time = the time of the first PCM
  frame written since the last start or seek + (sink position - position then) / rate. Without audio (or muted
  with no sink, or playbackRate != 1, where audio is skipped: time-stretching is a later item), the platform's
  monotonic clock drives it, scaled by playbackRate. The clock never passes the end of buffered data: there it stops,
  readyState drops to HAVE_CURRENT_DATA and waiting fires; data arriving restarts it.
- **A/V sync, written down:** audio is the master. Each tick shows the newest decoded video frame whose timestamp is
  at or before the clock; frames already behind the clock by more than one frame when they come out of the decoder
  are dropped and counted (getVideoPlaybackQuality, about:media); a frame ahead of the clock waits. Decoding runs
  ahead of the clock by at most 8 video and 16 audio samples outstanding and a queue of 4 decoded frames and 0.5 s of
  PCM. A seek flushes decoders and the sink and restarts feeding at the keyframe at or before the target; frames
  before the target are decoded and not shown. Ticks run at the earliest of: the next video frame's time, the next
  timeupdate, the PCM refill (every 20 ms while audio plays), so a paused or stalled player costs no ticks.

**Layout and drawing.** video is a replaced element (300x150 by default, its width/height attributes map to CSS, the
video's own size once known); audio with controls a 300x40 box, without controls display:none. The <video> box emits
`VIDEO u32 13, f32 x, y, width, height, u32 surface, u32 natural width, u32 natural height, u32 flags (0: object-fit
contain)`: the skin draws the surface's newest frame letterboxed on black, or may put a native video view over the
rect. Before the first frame (or when there is none) the poster image is drawn instead, through the image table like
an <img> (the <video>'s PageImage is its poster; posters fire no load events). controls draw a play/pause bar
(a rect and a triangle path) over the bottom of the box; a tap on it toggles play, which counts as the user gesture.
raster.c draws VIDEO from the skin's frame store (RasterPlatform.video); DisplayList.java and PageView draw the
black box (no decoder on the phone yet).

**about:media.** Per player: the element (#node), tag, currentSrc, networkState and readyState names, paused/ended/
seeking, currentTime and duration, the source kind (progressive or MediaSource, with each SourceBuffer's type, mode,
buffered ranges and bytes held against its cap), the tracks with codec strings, the decoders (open or why not),
frames decoded, shown and dropped, the audio sink, and the last error.

**Gates.** Red tests first for each part (demuxer tables against ffmpeg's own probe numbers for the fixtures, MSE
algorithm cases, the element's event sequence, the clock under a test clock); WPT html/semantics/embedded-content/
media-elements (2.1 MB, here) and media-source (2.7 MB) + media (14.7 MB, sized through the GitHub tree API: 17.5 MB
to add to the sparse checkout) in conformance-loop rounds; each demuxer fuzzed under ASan for a few minutes; host
suites with raw counts; wpt_fast 0 regressions; Speedometer 20/20; a page-load A/B on the 12 site fixtures (no media on
them, so it must be within noise: a page without media pays one compare per collected element).

### #89 status: what landed against the design above

- **Files.** src/c/media.h, media_internal.h, media.c (demux dispatch, sniffing, the MP3 frame reader, Opus TOC, codec
  strings, MIME rules, track buffers, the SourceBuffer algorithms), media_mp4.c, media_webm.c, media_player.{h,c} (the
  element, MediaSource/SourceBuffer state, the pipeline and clock, about:media's reports, the natives), media_fake.{h,c};
  src/js/media.js; hooks in js_seam.c (page and frame end, timers run the media core, taps), js_dom.c (src changes,
  <source> insertion, 20 media handler types), js_web.c (core-made requests, media answers, native.mediaNatives),
  layout.c/style.c (the boxes), raster.c (VIDEO), browser_about.c (about:media, the 11th page; about.media command row),
  both skins (Java: DisplayList/PageView know VIDEO and draw it black; Win32: link walker, raster video callback NULL),
  host platform (fake decoder and sink on its clock, frames counted).
- **Changes from the design, and why.**
  - *MP3 joined the containers.* WPT's audio tests pick sound_5.mp3 whenever canPlayType('audio/ogg') is "", and
    podcasts and plenty of sites serve audio/mpeg. It is a frame reader (no container), ~150 lines in media.c.
  - *Parsed media elements start loading after the parser's scripts ran* (DOMContentLoaded): this engine parses the
    whole document before any script runs, so a <video> after a <script src> would otherwise fire loadstart before the
    script that listens for it existed (a browser's parser reaches the element only after that script).
  - *A position within a second before the first buffered range counts as inside it* (readiness and the feed cursor):
    a stream with B-frames and no edit list starts its first frame at 83 ms, and MSE players append such streams.
    Chrome's SourceBufferStream has the same slack (1 s at the start); MSE's text has none.
  - *DOM insert of a fragment*: all children go in before any script among them runs (DOM "insert"), found by WPT
    dom/nodes/insertion-removing-steps/Node-appendChild-script-and-source-from-fragment.html, which used to pass only
    because NETWORK_NO_SOURCE was undefined on both sides of its assertion.
  - *Decoder output 2 = drained* added to the pull interface: "no output yet" and "no more output ever" must differ
    for the end of a stream, or the last frames of a B-frame stream would never be shown.
  - The init segment of a fragmented mp4 with no duration (mvhd 0, no mehd) gives MediaSource.duration +Infinity until
    endOfStream, as MSE says (the test first expected the buffered end).
- **Tools-only switches** (never set by the app): BrowserConfig.autoplay_allowed and Browser.Config.fakeMedia /
  autoplayAllowed (JNI tool flags: 1 load all images, 2 the fake decoder, 4 no autoplay policy), set by WptRunner.
- **What plays where.** Host (tests, WPT, SiteProbe): everything above, on the fake decoder. Android and Windows: no
  decoder yet (later items: MediaCodec, Media Foundation), so canPlayType answers "", isTypeSupported false, a <video>
  errors with MEDIA_ERR_SRC_NOT_SUPPORTED and shows its poster or a black box; YouTube's player sees no MSE support.
- **WPT** (reports/conformance/wpt-media-89.md; corpus 819e9fa, /media and /media-source added to the sparse
  checkout, runner on the host JVM with the fake decoder and no autoplay policy, 12 s per test): html/semantics/
  embedded-content/media-elements + media-source, 332 tests run: baseline (the core before #89) 27 passed / 245
  subtests; after four rounds 163 / 970. Newly failing against the baseline: 4, explained there (attribute namespaces
  are not modelled; three track reftests passed only because nothing was drawn). What is left is mostly text tracks
  (~125 tests). 64 of the passing tests are in the fast gate (wpt_fast).
- **Fuzzing** (tests/fuzz_media.c, gcc ASan+UBSan, mutated fixtures with size fields aimed at): mp4 180 s 13 859 inputs,
  WebM 180 s 12 173 inputs, MP3 120 s 45 323 inputs; 0 crashes, 0 leaks.

### #89 page-load A/B (ab-measure): no media on the page

tests/measure/load_bench.sh A_KIND=core BEFORE_REV=2045509 (A = main before #89, B = e242f2c: the media core, the 20
media handler accessors, the prelude's media forwarders, the hooks that look for media), 12 site fixtures (none has a
media element), 15 rounds of A, B, A2, 5 loads per site per process after a warm-up, gcc -O2 both sides, same JVM; host
under load from two other lanes compiling in ~/projects/browser-wt (load 2.0-2.9), phone not measured
[logs/220931-89-load-ab.log, logs/220931-89-load-ab.verdict.txt].
- First paint geomean B/A **1.026 [95 %: 0.927, 1.083]** against the A/A floor **1.059 [0.935, 1.265]**; complete
  **1.009 [0.918, 1.071]** against **1.052 [0.941, 1.257]**: within noise. Per site the floors are 14-100 % (only
  wikipedia and dotnet complete come under 20 %, both within noise).
- My reading, not a measurement: the min ratios lean the slow way (10 of 12 first-paint mins above 1.0, by 0.1-6.5 %),
  so a cost of a few percent is not ruled out on this machine under this load. What a page without media now runs:
  the prelude defines 53 forwarding accessors, 18 constants and 7 lazy globals for the media interfaces, the window and
  element prototypes get 20 more on<event> accessors (C), and each job checkpoint and node removal makes one NULL
  check. The prelude A/B on the same machine [logs/224155-89-prelude-ab.log, .verdict.txt] could not resolve it
  (floors 56-107 % with the other lanes compiling). Kept; if a quieter run shows a cost, the forwarders can be
  installed when the page first makes a media element instead of with every page.
- **Released** (not published, not run on a device): out/browser-m34.apk (versionCode 38, 4 851 412 B, sha256
  531733fc...), checks 19/0; out/browser-m35.exe (3 314 176 B, sha256 92407890...), checks 6/0; both download pages
  verified. Neither plays video: Android needs MediaCodec, Windows Media Foundation (later items); until then both
  platforms report no decoders.
- **Next parts, in the order YouTube needs them:** the Android decoder seam (MediaCodec through Java, a SurfaceView or
  a texture for the VIDEO rect, AudioTrack as the sink), then YouTube's own player traffic (range requests and its
  googlevideo URLs, which this part's 64 MB whole-file rule does not cover), then text tracks if captions are wanted
  natively (YouTube draws its own).
## #90: the Linux desktop skin (owner 2026-10-23: "maybe do linux port to test with ease"; design written before code)

Goal: one binary, out/browser-m<N>-linux, that runs the whole core on this VM under Xvfb, so a page can be loaded,
looked at (screenshot) and poked from a script without the phone or Windows. A thin skin like src/win32, written by
hand over the OS's own APIs; the core is untouched unless a POSIX gap shows up.

- **Files.** src/linux: linux_skin.h (App, the shared copies, threads and who touches what), linux_bindings.h (keys as
  X keysyms and the chrome's buttons, as data: no X11 include, so test_browser checks the names like Win32's),
  linux_main.c (main, the X11 window and event loop, input, clipboard, IME, painting; the chrome is a display list in
  layout.h's format drawn by raster.c, ported from win32_main.c), linux_platform.c (the core thread and platform.h's
  callbacks, XDG paths, downloads, iconv for legacy charsets), linux_http.c (HTTP/1.1 over our own sockets, TLS by
  the system's OpenSSL), linux_text.c (FreeType glyphs, fontconfig for faces and fallback), linux_media.c
  (libavcodec decoders behind the pull seam, an ALSA sink, the fake clock sink when there is no sound card).
- **Threads** as on Win32: the UI thread owns the X connection, input and painting; the core thread owns the Browser
  and every Platform callback and never touches X: it copies what it shows into App's shared fields under a rwlock
  and writes a byte into a pipe the UI thread polls beside the X socket (Xlib is not made thread-safe: one thread
  talks to the server). One thread per HTTP exchange. Signals (SIGTERM, SIGINT) write a quit byte into the same pipe.
- **Drawing.** One BGRA buffer the size of the window, shared with the X server through MIT-SHM when the server is
  local (XShmPutImage + XSync before the next paint writes it), else a plain XPutImage. raster.c's pixel layout
  (0xAARRGGBB words) is a depth-24 TrueColor ZPixmap's on little-endian, checked at start. Scale = Xft.dpi / 96.
- **Text.** fontconfig picks the faces ("sans-serif", "monospace", regular and bold); the advance table layout
  measures with is each face's unhinted advance in font units / units per em, and a code point the face lacks takes
  the advance of the first fallback font (FcFontSort order) that has it. Glyphs: FreeType, grey AA, light hinting
  (vertical only), so the quarter-pixel pen offset raster passes is honoured (FT_Set_Transform delta; Win32 drops it).
  No italic face: the regular one sheared (synthetic oblique); no bold face: FT_Outline_Embolden. Colour emoji
  (CBDT/COLR) are not drawn: the glyph callback is a coverage mask.
- **Network.** platform.h's one exchange: our own HTTP/1.1 client (the host platform's code grown up): keep-alive with
  an idle pool keyed by scheme://host:port (checked readable-means-dead before reuse; one retry for idempotent methods
  when a reused connection dies before any response byte), chunked and Content-Length framing, gzip/deflate
  through the system zlib (whole answers and stream pieces alike; Content-Encoding and Content-Length are taken off
  what the core sees, as OkHttp does on Android), TLS 1.2+ by OpenSSL over our socket (system trust store, SNI,
  host name checked, ALPN http/1.1). Redirects, cookies, caps and charsets stay the core's. A cancel shuts the
  socket down, so a blocked read returns at once; every request still ends with one answer (#81).
- **Media** (#89's seam): libavcodec decodes (H.264, HEVC, VP8, VP9, AV1 through libdav1d, AAC, MP3, Opus, Vorbis,
  FLAC: whatever the system's build has; media_supports asks it), swscale makes BGRA, swresample makes float PCM; our
  demuxers stay in the core. Sink: ALSA "default", float, ~100 ms buffer, position = written - delay. Without a sound
  card (this VM), the sink is media_fake's clock sink, so playback and A/V sync still run at the clock's pace.
- **Files.** $XDG_DATA_HOME/browser (session, cookies, pages, crash files), $XDG_CACHE_HOME/browser (bytecode),
  downloads into XDG_DOWNLOAD_DIR from user-dirs.dirs, else ~/Downloads.
- **Testing on this VM.** scripts/run-linux-xvfb.sh starts Xvfb :99 (if not up), the binary with --trace (chrome and
  paints as lines on stderr), waits for the load, and takes a PNG with tests/linux_grab.c (XGetImage -> PNG; xwd is not
  installed here). tests/run.sh gains linux_smoke: local http + https (a throwaway CA through SSL_CERT_FILE) with
  chunked, gzip and keep-alive counted by the server, example.com live (skipped, said so, when offline), and tabs
  restoring across a SIGTERM and a restart.

### #90 status: what landed against the design above

- **Files.** src/linux: linux_main.c 1850 lines (window, event loop, input, clipboard, painting, the chrome as a
  display list), linux_platform.c 863 (core thread, Platform callbacks, XDG paths, downloads, iconv), linux_http.c 1310,
  linux_text.c 331, linux_media.c 627, linux_skin.h 421, linux_bindings.h 103. Tools: scripts/build-linux.sh,
  scripts/run-linux-xvfb.sh, scripts/check-linux.sh, tests/linux_grab.c (XGetImage -> PNG), tests/linux_input.c
  (synthetic X events), tests/linux_smoke/ (check.sh, server.py, png_stats.py, site/). The core is untouched; shared
  test code changed in two places: tests/test_browser.c (the Linux binding tables are checked like Win32's) and
  tests/run.sh (-I src/linux for it; the linux_smoke suite).
- **out/browser-m36-linux**: 2835816 B stripped, sha256 2a0b916e46800f03ad42286f2f437f6a36728465e7559972361740e0465f81f4,
  zig cc (clang 22.1.8) -O2, dynamically linked to libX11/libXext, OpenSSL 3 (libssl/libcrypto), FreeType, fontconfig,
  ALSA, libavcodec 61/libswscale/libswresample/libavutil, zlib, glibc >= 2.38 (newest symbol version used). m36 because
  #89 reserved m34 (APK) and m35 (exe) at main e242f2c. Not published; there is no Linux download page.
- **Changes from the design, and why.**
  - *Exchange threads get 1 MB of stack, not Win32's 256 KB*: glibc carves each thread's static TLS out of its stack and
    the core's is 332 KB (readelf: TLS MemSiz 0x51160; style.c's share table and match lists, css.c's and selector.c's
    caches), so 256 KB failed every pthread_create with EINVAL ("IOException: no thread" on the first run). Threads that
    set their own small stacks inside libraries (libdav1d's workers) pay the same 332 KB; AV1 decodes in the smoke
    test, nothing bigger was tried.
  - *At most 6 exchanges in flight per scheme://host:port*, as browsers do on HTTP/1.1: a page of many images reuses a
    few kept-alive connections instead of opening one each (Hacker News live: 27 requests on 2 TLS connections,
    logs/223129-l90-hn-live.log). Streams count too, as in Chrome.
  - *ALSA starts on the first frame written* (sw params start threshold 1). snd_pcm_set_params' default waits for a
    full buffer, so a device given less than 100 ms after a flush never starts and the audio clock never moves: found
    red with ALSA's null device (which never starts on its own), the same stall a card would show after a seek into a
    track's last 100 ms.
  - *WebP pictures through libavcodec* (decode_image): still WebP with alpha works (premultiplied here); animated WebP
    is refused by this libavcodec and AVIF has no decoder, so both stay broken as on Windows.
  - *Screenshots and input without xwd/XTest*: neither x11-apps nor libxtst-dev is installed; tests/linux_grab.c and
    tests/linux_input.c do the two jobs over plain Xlib (the skin accepts synthetic events).
- **Tested** (linux_smoke, 24 cases, run against out/browser-m36-linux: 24/0/0, logs/223037-l90-smoke-m36-linux.log; the
  same under ASan+UBSan with gcc 14: 24/0/0 and no report, logs/222817-l90-smoke-asan-2.log): local http and https
  (throwaway CA via SSL_CERT_FILE; without it "certificate verify failed"), gzip + chunked + keep-alive counted by the
  server, a streamed gzip fetch(), a 302 followed by the core, example.com live, tabs restored after SIGTERM, H.264+AAC,
  VP9+Opus and AV1 <video> through libavcodec (frames on screen), the ALSA null device as sink, a WebP with alpha, the
  XPutImage path on an Xvfb without MIT-SHM, and synthetic input: typing into a page's field, the wheel, a link click,
  Alt+Left, Ctrl+L + typing + Enter, CLIPBOARD to and from another client, Ctrl+T, the palette, and a window manager's
  close. Screens: reports/linux/m36-{example,local-page,media-h264,hackernews-live}.png.
- **Not done, with reasons.** HTTP/2, proxies (HTTP_PROXY is not read), TLS session resumption, cancelling a DNS
  lookup. IME: committed text only through XIM (no preedit drawn, no spot location); only plain typing was tested (no
  IME on the VM). Pastes over 1 MB (INCR) and the PRIMARY selection (middle click). Pages get no key events from the
  skin (as on Win32), no text selection, no scrollbars or drag scrolling. Colour emoji (the glyph callback is a coverage
  mask). Opus pre-skip is not trimmed (6.5 ms). A failed ALSA open switches the whole process to the silent clock sink.
  The chrome code is a copy of win32_main.c's on X11 terms; lifting it into one file both skins include is a follow-up
  (it touches the Win32 skin, which nothing here can run).
- **Not measured, no claim:** paint time, page-load time, memory, anything about audio on a real sound card (this VM has
  none: the clock sink and ALSA's null device were what ran) or A/V sync on one.
- **Found on the way, core, not fixed here.** (1) The core thread's thread-local caches (style.c compute_styles and
  plan_restyle, css.c css_scratch_begin) are never freed when the core thread ends: 14 allocations / 60262 B at exit
  in an ASan leak run with two tabs (logs/221119-l90-asan-leaks-trace.log); only a skin whose core thread ends before
  the process (this one) shows it. (2) A background tab's script-set title reaches its tab label only when the tab is
  laid out (browser_present reads document_title), so background labels go stale until shown. (3) Code points past
  the 768-entry advance table take an 'n' width: Cyrillic 'ы' and U+2019 visibly overlap or gap on Linux's DejaVu
  (reports/linux/m36-example.png), as the same rule does wherever a skin's font differs from the average.
- **#92 merge** (2026-10-23): branch linux merged into main at 1b0e534 (conflicts only in the NOTES/PROGRESS appends);
  host suites failed 0 with linux_smoke 24/0/0; Linux binary m37 (2835816 B, sha256 8c408e3f...) built from main,
  checks 9/0, smoke 24/0/0 against it.

## #93 YouTube on the Linux build: what it changed and what it cost

- Page-load A/B (tests/measure/load_bench.sh A_KIND=core BEFORE_REV=1769159, B = e1cade3, 12 sites, 15 rounds x A, B, A2,
  5 loads per site per process; host loaded by other lanes, load average 4.7-5.9 on 2 vCPUs at start)
  [logs/022932-93-load-ab.log, .verdict.txt]: first paint geomean B/A 1.050 [1.019, 1.075] against the A/A floor 1.023
  [0.998, 1.037]; complete 1.040 [1.012, 1.060] against 1.008 [0.988, 1.029]. Per site 22 of 24 rows within noise;
  google-home complete slower by 7.4 % (floor 6.1), marginalia complete slower by 11.2 % (floor 7.8). Reading: a cost of
  a few % is likely but not pinned down under this load. Prelude A/B (tests/measure/prelude_ab.sh 1769159)
  [logs/030153-93-prelude-ab.log, .verdict.txt]: 4 of 4 rows within noise (medians +0.4 to +4.5 %, floors 4.4-6.1 %),
  page arena +64 KB on "touched" pages. Suspects, not measured one by one: reflected attributes now installed per tag
  interface (about 2-3x the getter/setter function objects per realm), the per-realm History map, flex stretch layouts.
  One cost removed after the A/B: the template-contents walk on deep clones ran on every deep clone; it now runs only
  once a template's contents exist in the realm. Kept: these are standard behaviour YouTube needs; re-measure on a quiet
  machine, and per suspect, if the cost matters.
- Limits set from YouTube measurements: page JS heap 320 MB (205 MB high-water x 1.5; about:memory "JS heap"), script
  and timer budget 20 s (longest run 4.1 s here, about five times that), whole-body fetch cap 32 MB (its app script is
  10.8 MB). One heap cap for every platform: a page needs the same heap on a phone; the sum over many tabs is not bounded
  by a per-page cap.

## #91: video and audio on the phone: MediaCodec, AAudio, a native video surface (2026-10-23, branch amedia)

The YouTube goal's Android half: platform.h's media calls (#89) on the phone, in C through the NDK. Nothing here ran
on a device (owner rule: no emulator); what was checked, and how, is at the end with the owner's phone checklist.

**Files.** src/c/mediacodec_config.{h,c}: what MediaCodec is handed, platform-free byte transforms (codec string ->
MIME type, profile, level; configuration record -> csd-N; length-prefixed NAL units -> start codes; YUV layouts ->
BGRA; PCM -> float). src/c/media_android.{h,c}: the Platform media functions on AMediaCodec, AAudio and ANativeWindow,
plugged by jni_browser.c on Android (tools mode keeps the fake decoder). Java: Browser.Skin's four video calls
(videoSurface, videoShown, videoGone, videoPixels; host skins inherit no-op defaults), MainActivity.Shell.Video (a
SurfaceTexture per <video> surface), the TextureView layer under PageView, PageView's transparent picture rectangle,
DisplayList's VIDEO side table. Seam (platform.h): PlatformMediaConfig.surface, PLATFORM_MEDIA_HELD_FRAMES and its
contract, Platform.media_status (about:media's platform line). Tests: tests/test_mediacodec.c, tests/test_media_android.c
on tests/fake_ndk (headers and fakes for the NDK calls used), ShellTest's VIDEO cases, check.sh's media checks.

**Decoders.** AMediaCodec in synchronous mode: dequeue with timeout 0 is exactly the seam's pull model, and the core
already polls (5 ms while a picture is pending, the frame/PCM ticks while playing), so no wake and no callback thread.
Which decoder: on API 36 the codec store from C (AMediaCodecStore_findNextDecoderForFormat with mime, profile, level,
and the track's size at open; reached by dlsym because the APK's minSdk is 26; secure-only decoders skipped); below 36
MediaCodecList.findDecoderForFormat called over JNI from C (the framework's answer, no Java of ours); with neither,
createDecoderByType at open and canPlayType says "" (no guess). The same question answers canPlayType and
MediaSource.isTypeSupported, so the answer is the device's, per profile and level. Refused before asking: PQ and HLG
transfer functions in vp09/av01 strings (the TextureView composes in SDR: YouTube would send HDR and the owner would
see washed-out colour), AV1 High/Professional and HEVC range extensions (Android has no constant for them).
Constrained Baseline/High ask for Baseline/High (a superset decoder decodes them; not every decoder lists the
constrained constants).

**csd per Android's MediaCodec table.** H.264: SPS -> csd-0, PPS -> csd-1, Annex B. HEVC: every hvcC array (VPS, SPS,
PPS, SEI) -> csd-0. AV1: the av1C record. VP9: WebM's CodecPrivate feature list, made from an mp4 vpcC (WebM's passes
as it is). AAC: the AudioSpecificConfig. Opus: OpusHead, the codec delay in ns, the seek pre-roll (80 ms) in ns: AOSP's
C2SoftOpusDec (read on main) keeps each input's timestamp on its output and discards the delay at the start and the
pre-roll after a flush, so what the core places by timestamp stays in sync (after a seek the first 80 ms are not
heard). Vorbis: identification and setup headers out of the Xiph lacing. FLAC: fLaC and its blocks. Samples' NAL
length prefixes are rewritten to start codes straight into the codec's input buffer (no extra copy). Checked against
ffmpeg's h264_mp4toannexb / hevc_mp4toannexb output for the fixtures (lengths and Adler-32 in test_mediacodec.c).

**Video out: a native surface, no CPU copy.** The core now names the element's surface when it opens a video decoder.
The skin makes a SurfaceTexture for it on the core thread, detached from any GL context (the API 26 constructor), and
a Surface over it; C takes its ANativeWindow and configures the decoder on it. A TextureView under PageView shows the
texture at the picture's rectangle (object-fit contain from the VIDEO item's natural size). While such a view is
placed, PageView draws into a hardware layer and clears the picture's rectangle (PorterDuff CLEAR): what the page draws
after the <video> (YouTube's own controls) lands on top, what it drew before stays under, and the page's clips and
fixed layers apply to the hole for free. The texture lives as long as the core needs it (process lifetime, like the
core): a recreated Activity or the background keeps decoding into it, the next Activity makes a new TextureView over
the same texture (onSurfaceTextureDestroyed answers false: the texture is not the view's).
- *Why not SurfaceView:* its surface dies with the window (background, a new Activity), so the codec would need a
  placeholder surface and setOutputSurface swaps synchronised with the UI thread's surfaceDestroyed. A TextureView
  over our own texture has none of that. Its cost: composition through the GPU, and PageView's hardware layer
  (a full-view texture) while a video is shown. Not measured on a phone.
- *Held pictures* (platform.h's contract): the core keeps at most 4 decoded pictures and drops the ones the clock
  passed (and all before a seek target) without a word. The platform lets the oldest go beyond 4, the older ones when
  a newer one is shown, all of them at a flush or close. Without that rule a codec stalls for good: the fake with 6
  output buffers stopped after 6 pictures taken before a seek target (a mutation run of test_media_android:
  "taken 6, codec stalls 34", logs/222850-91-media-android-mutations.log). Handles carry a per-output serial, so a
  handle never names a reused buffer.
- *No view on the texture* (another tab, the app in the background): one picture is rendered to wait there, later
  ones are let go unrendered, so the codec never queues into a texture nobody consumes.
- *Fallback, bytes:* when the skin gives no Surface (the SurfaceTexture threw) or configure on the window fails, the
  decoder outputs YUV (COLOR_FormatYUV420Flexible asked; layout from the output format's image-data MediaImage2, else
  color-format 19/21/0x7FA30C04 with stride and slice-height), converted to BGRA in C (BT.601/709/2020 from
  color-standard, limited or full from color-range), through the core to the skin as RGBA into two Bitmaps PageView
  draws. about:media's platform line names each decoder's mode and why.

**Audio.** One AAudio stream per sink: float, the decoder's rate and channels (at most 2: AAC decoders mix down with
max-output-channel_count 2, anything wider is mixed down in C), PERFORMANCE_MODE_NONE (steady periods, regular
timestamps), half a second of buffer so a core thread busy with page script does not starve it (not measured on a
phone). The clock: frames written less what the stream still holds, where "holds" is the stream's frames written less
its presented position (an AAudio timestamp carried to now, at most 200 ms and only if taken since the last start,
else frames read); it never goes back, and frames from before a flush never count as held. A flush before the first
start reopens the stream (AAudio flushes only a paused one). A device that goes away (headphones): the error callback
sets a flag, the next call opens a new stream, and the frames the old one held count as heard (the core numbered them
written; the clock moves past them).

**Core change.** media_player.c's VIDEO_OUTSTANDING 8 -> 24: a hardware H.264 decoder may hold a whole DPB (16
frames when the VUI does not bound reordering) before its first output; with 8 in flight it would never give one.
The codec's input queue is the real limit (feed answers full). The fake decoder still says full at 8: host behaviour
is unchanged (media_element 33/0).

**Leaks.** Decoders, sinks and surfaces are fixed slots in AndroidMedia (the skin's, process lifetime). about:media's
platform line counts each open, opened and closed, and the pictures let go unrendered: after leaving a page with
video, "decoders 0 open", "AAudio sinks 0 open", "surfaces 0 held" is the phone's leak check.

**Known limits.** Rotation metadata and pixel aspect ratio ignored. HDR refused. During a fling the TextureView may
trail the page by one frame (its translation is set from computeScroll). An MSE quality switch (a new init segment)
reopens the decoder: possibly a flash at the switch. No DRM (Widevine): protected content does not play. Audio in a
background tab keeps playing (nothing pauses media when its tab is hidden).

**Checked here** (host, no device): mediacodec 114/0 and media_android 41/0 (both also under gcc ASan+UBSan; two
mutants of media_android.c caught), media_element 33/0 and about 72/0 with the seam change, ShellTest's VIDEO cases,
the NDK compile of both ABIs with -Werror, check.sh: libmediandk/libaaudio/libandroid NEEDED, the media imports
resolved against API 26 stubs, the API 36 store reached by dlsym and never imported, the Browser video methods in the
dex with the signatures C looks up.

**Phone checklist (owner).** Report what each step showed; about:media's platform line is the one to copy.
1. Open about:media: the platform line reads "MediaCodec on API 36 (decoders chosen by the codec store); decoders 0
   open ...". On another phone below Android 16: "... chosen by MediaCodecList".
2. A plain mp4 <video>: https://www.w3schools.com/html/html5_video.asp (H.264 + AAC). Tap the video's play bar:
   picture moves, sound plays, in sync. about:media in another tab: the decoders' names and "surface N", frames
   shown rising, dropped low, clock "audio". Scroll while it plays: the picture stays inside its box; the page's text
   above/below stays on top of nothing it should not cover.
3. An MSE page: https://nickdesaulniers.github.io/netfix/demo/bufferAll.html (fragmented mp4 through MediaSource).
   It should play like step 2.
4. m.youtube.com: open a video. Does the player load, play, show its own controls on top of the picture, seek?
   Copy about:media and export the error log afterwards either way.
5. While a video plays: switch tabs and back, put the app in the background and back, lock the screen and unlock.
   Expected: sound continues in the background; the picture is back when the tab/app is (it may show a stale frame
   for an instant).
6. Leave the page (navigate, or close the tab), then about:media: "decoders 0 open", "AAudio sinks 0 open", "surfaces
   0 held". Anything above 0 there is a leak: report the line.
## #94: text widths past Latin (owner via #90's finding; design written before code, 2026-10-23)

The bug: `layout_measure_text` reads the 768-entry advance table and gives every code point past it the face's 'n'
width (the wide em for CJK). Raster skins (Linux, Win32) move the pen by the same table, so Cyrillic glyphs wider than
'n' (ж ш щ ы ю м) overlap their neighbours and narrow ones (г, U+2019) leave gaps (reports/linux/m36-example.png). On
Android drawText draws the run with its real widths, so the run's end lands past where layout put the next item.

- **Advances past the table are measured, once per (face, code point), lazily.** `FontMetrics` gains one pointer,
  `measured` (a `FontAdvanceCache`, layout.h): NULL keeps today's estimates. The cache is an open-addressing table keyed
  by face and code point (one table, the face in the key: per-face in effect, one probe loop), values in em like the
  table's. It lives in an arena (the table from arena_alloc, regrown at 3/4 load by doubling, the old one released to
  the arena's free list), capped at 128 K slots (1 MB): past the cap a new code point takes the estimate. The 768 table
  stays the fast path: a Latin page never reaches the cache (one compare per code point, as today).
- **Batched per text run.** The first miss in a run walks the rest of the run, puts each distinct missing code point
  in the table as pending (so a repeat in the run is not asked twice), and hands them to the platform in batches of up
  to 256: `measure_advances(context, face, code_points, count, advances)`, then sums again. A page in Russian asks for
  each distinct letter once per face for the process; a second layout asks for nothing (test counts both).
- **Zero width in the core.** Nonspacing and enclosing marks (Mn, Me) and Default_Ignorable_Code_Point (ZWSP, ZWJ,
  ZWNJ, LRM/RLM, bidi controls, variation selectors, BOM, tags...) are 0 wide whatever the platform says: a platform
  measuring an isolated mark answers with a dotted circle or the mark's own advance (HarfBuzz and DirectWrite do), and
  shaped text puts marks on their base. They are decided before the platform is asked and never sent. The ranges come
  from the host Python's unicodedata (Mn, Me) plus DerivedCoreProperties' DI list, generated by
  scripts/gen-zero-width.py into src/c/zero_width.h (checked in; the script re-makes it). They apply with or without a
  measuring platform. Code points under 768 keep the table's value (U+00AD included: the platform measured it).
- **One cache per thread that lays out; no locks in layout.** The core thread's cache belongs to the Browser (its
  process arena), made in browser_create when Platform.measure_advances is set; the `measured` of the FontMetrics a
  skin passes is ignored there. A skin that lays out its own chrome on its UI thread (Win32, Linux) gives its own
  FontMetrics a second cache over its UI-thread font objects. The two never share memory; they agree because both ask
  the same function over the same font files.
- **Measuring agrees with drawing.** Each skin measures with the font it draws with:
  - Android: `Browser.Skin.measureAdvances` (one JNI crossing per batch) -> PageView with a Paint the core thread
    owns, the same Typefaces drawText uses, each code point measured alone (getTextWidths over its UTF-16 units).
  - Linux: FreeType's unhinted advance of the face or of fontconfig's first fallback that has the code point (the
    function that fills the table today); the core thread and the UI thread share the FT_Faces under one mutex.
    raster's glyph callback now advances the pen by `layout_code_point_advance` on the UI thread's cache.
  - Win32: GetCharABCWidthsFloatW at the 2048 px measuring em for the BMP, from the face's font or the first fallback
    family that has the glyph (the order rasterize uses), GetTextExtentPoint32W for a supplementary code point; a DC
    per thread. Compiled here (windows_compile), not run: no Windows and no Wine on this VM.
  - Host (tests): a deterministic table, nonzero for marks like a real platform's isolated measure; the platform's own
    measure of a line (tests) puts marks at zero, as a shaper would.
- **Out of scope, said so:** shaping (kerning, ligatures, Arabic joining forms, Indic conjuncts: each code point is
  measured alone), right-to-left (bidi reordering and RTL shaping; Hebrew and Arabic get correct per-letter widths but
  raster skins draw them in logical order, as before), emoji ZWJ sequences (the joiner is zero, each emoji measured).
- **The two core findings from #90** ride along, one commit each with a red test: the core thread's thread-local
  caches (style.c, css.c) freed when the core thread ends (browser_destroy, on that thread), and a background tab's
  script-set title reaching its tab label without the tab being shown (the title sync runs for background tabs whose
  page changed, at the frame, without laying them out).
- **Gates:** host suites raw counts, wpt_fast 0 regressions, Speedometer 20/20, a layout A/B (ab-measure) on Latin
  fixtures (Latin must not get slower) and on the Russian fixture, the Linux build's overlap check under Xvfb (a
  linux_smoke case counting glyph columns, and a Russian Wikipedia fixture screenshot before/after).

### #94 status: what landed against the design above

- **Files.** src/c/layout.{h,c} (FontAdvanceCache, fill_run, layout_code_point_advance, layout_zero_width), src/c/zero_width.h
  (generated, 353 ranges; scripts/gen-zero-width.py), src/c/platform.h (measure_advances), src/c/browser.c (the core's
  cache in browser_create; sync_title; the thread scratch released in browser_destroy), src/c/browser_tab.c +
  browser_internal.h (title_stale), src/c/style.{h,c} + css.{h,c} (style_release_thread_scratch,
  css_release_thread_scratch), src/host/host_platform.{h,c} (host_advance, host_measure_line, measure_advances,
  tab_labels), src/c/jni_browser.c + Browser.java + MainActivity.java + PageView.java (Android), src/linux/linux_text.c +
  linux_platform.c + linux_skin.h (Linux), src/win32/win32_text.c + win32_platform.c + win32_skin.h (Win32).
- **Changes from the design.** One open-addressing table for the four faces (face in the key) rather than four
  tables: the same per-face answers, one probe loop. A full cache (at the cap or out of memory) stops filling and stops
  walking runs: without that a run of uncached code points past the cap re-walked its rest per miss (test_layout
  advance_cache_cap_linear: 19.5 s quadratic -> linear). Android's tools (HostSkin on the host JVM: WptRunner,
  Screenshot, BrowserTest) answer false and keep the estimates, as before; only the phone measures.
- **Tests.** test_layout: 8 zero_width_* cases and 9 advance_cache_* cases. test_browser: text_width_{cyrillic,
  cyrillic_accent,greek,armenian,hebrew_points,thai}_{regular,bold} against host_measure_line, text_each_letter_measured_once
  (a Russian page: 2 calls for 5 code points), text_relayout_measures_nothing, text_canvas_measure,
  background_tab_title_updates_label, core_thread_scratch_freed. linux_smoke: text_widths (ink runs per line).
- **Measured.** Layout A/B (ab-measure, tests/measure/layout_ab.sh, gcc 14.2 -O2, 15 rounds x 21 first frames, A B A2,
  host under load from one other lane; logs/234650-94-layout-ab.log, verdict logs/234832-94-layout-ab-verdict.log), B
  on the product path (cache + measuring function): layout medians hackernews +1.4 % (A/A floor +-2.3 %), wikipedia
  +0.8 % (+-3.1 %), kagi +1.2 % (+-4.7 %), wikipedia-ru +2.5 % (+-3.8 %): all within noise, so Latin pages are not
  measurably slower; style+layout totals -0.6 .. +0.7 %, within noise. The Latin fast path is the table read it was;
  a non-Latin code point costs one probe of an 8-byte-slot table instead of an array read. Phone: not measured.
- **Seen on screen** (Linux under Xvfb, DejaVu): reports/linux/94-scripts-{before,after}.png (ink runs per line of ten
  wide letters: 1 before, 10 after), reports/linux/94-wikipedia-ru-{before,after}.png (the saved ru.wikipedia page,
  served by tests/linux_smoke/map_server.py inside `unshare -rn`, no live requests).
- **#90's findings.** Leak pass on the Linux skin (ASan, two tabs, SIGTERM): base "56766 byte(s) leaked in 14
  allocation(s)", now no report (logs/234452-94-asan-leaks-base.log, logs/233306-94-asan-leaks-new.log). The same run
  shows the background title: the base's label stays "Linux smoke script", now "Linux smoke ok 30…".
- **Not done, said so.** Right-to-left and shaping (above). HostSkin (the JVM tools: WptRunner, Screenshot) keeps the
  estimates past the table; Screenshot.java could measure with its AWT fonts the same way if its pictures of
  non-Latin pages start to matter. Win32 is compiled and linked here, not run (no Windows, no Wine). Android is
  compiled (javac, NDK clang), not run (no device by rule): the phone's numbers come from the owner.

## #97 decision: #94's Latin layout cost is accepted (owner 2026-10-24)

- **The decision.** The owner accepted the measured layout cost of #94's text path on Latin pages and asked for the
  release (m43 APK, m44 exe, m45 Linux) without first optimizing the measuring path or reverting the merge.
- **The numbers it was decided on.** tests/measure/layout_ab.sh, gcc 14.2 -O2, base 237094d (main before the text
  merge) vs new 9ace090, 21 first frames per process, rounds of base/new/base2 (base2 = the A/A noise floor), load
  average 4.1-4.7 on 2 vCPUs with other lanes running. Medians over rounds:
  - Pooled, 30 rounds per side (logs/040818-97-layout-ab-kagi-pooled.log, verdict
    logs/051237-97-layout-ab-pooled-verdict.log): layout hackernews 1450.2 -> 1485.1 us, +2.4 % (floor +-2.1 %),
    SLOWER; kagi 611.1 -> 625.5 us, +2.4 % (floor +-1.2 %), SLOWER. Style+layout totals within noise: hackernews
    +2.3 % (floor +-4.7 %), kagi +0.7 % (floor +-3.8 %).
  - Run 1, 15 rounds (logs/040519-97-layout-ab.log, verdict logs/040643-97-layout-ab-verdict.log): layout hackernews
    +1.9 % (+-3.5 %) and wikipedia +3.1 % (+-4.3 %) within noise, kagi +3.5 % (+-1.7 %) SLOWER; kagi total +3.1 %
    (+-1.9 %) SLOWER.
  - Run 2, 15 rounds (logs/040652-97-layout-ab-kagi-2.log, verdict logs/040758-97-layout-ab-kagi-2-verdict.log): layout
    kagi +1.7 % (+-3.4 %), hackernews +2.2 % (+-2.9 %), within noise.
  - Every layout median in these runs was positive (+1.7 to +3.5 %); #94's own A/B on its branch had the same sign
    with wider floors (+0.8 to +1.4 %, "#94 status" above).
- **What it means in time.** About 15-35 us of layout per first frame on these fixtures (hackernews +34.9 us, kagi
  +14.4 us pooled), on this x86_64 host. Phone: not measured.
- **Why it is kept.** The cost buys measured widths for every script past Latin (Cyrillic, Greek, Hebrew, Thai...),
  which were wrong before (#94's red tests: a Cyrillic line laid out 288 px against the platform's 320 px). The page's
  style+layout total did not move outside the floor on either site. Where the 2.4 % goes is not measured. Code points
  under FONT_TABLE_SIZE still take the plain table read (src/c/layout.c layout_code_point_advance and
  layout_measure_text), so the per-letter Latin path is not it. Suspects: the past-table code points these pages do
  have (punctuation, symbols) now go through past_table_advance (a cache probe; the bench runs with a measuring
  function, tests/measure/style_bench.c:97), and code generation in the hot loops around the new call. If the cost
  starts to matter, count past-table code points per fixture and profile one site on a quiet machine first.

## #98: #94's Latin layout cost won back (2026-10-24)

- **Where it went.** Not the cache, not the zero-width table, not batching: Latin code points never reach any of them.
  It was register allocation. layout_measure_text's loop gained a call to past_table_advance, which can call the
  platform through a function pointer (cache->measure). Every xmm register is caller-saved on x86-64, so gcc 14 -O2 kept
  the running total on the stack for the whole loop: a load, an add and a store per Latin code point, plus a bigger
  prologue and epilogue on every call. Before #94 the loop only called decode_utf8 and is_wide, static functions gcc
  can see into (IPA register allocation), so the total stayed in %xmm1. Seen in the disassembly of both benches, and
  in the sampler (tests/measure/profile/pc_sampler, hackernews, 900 frames a side): layout_measure_text 131.6 + 13.4
  -> 176.3 us a frame, the new time on the add, the decode line and the epilogue (logs/052846-98-profile-hackernews.log,
  logs/052854-98-profile-hackernews-lines.log).
- **The fix.** The Latin loop reads the table and nothing else. At the first code point past the table it hands the
  rest of the run, and its running total, to measure_past_table (noinline), which is the old loop. The sum is added
  in the same order as before, so widths do not change. A run with nothing past Latin never leaves the fast loop: that
  is the "one branch per run", with no pre-pass over the bytes. Guard test test_layout advance_cache_latin_then_past_table
  (Latin, then Greek, then Latin in one run).
- **Measured** (tests/measure/layout_ab.sh, 15 rounds x 21 first frames, base/new/base2, quiet host: load 0.9-1.1 on 2
  vCPUs, no other lane running; phone: not measured):

  | A/B | compiler | layout hackernews | wikipedia | kagi | log |
  |---|---|---|---|---|---|
  | pre-#94 237094d vs fix (the gate) | gcc 14.2 -O2 | -0.3 % (+-1.2) | +0.7 % (+-2.4) | -0.0 % (+-1.2) | logs/053319-98-layout-ab-gate.log |
  | pre-#94 vs fix | clang 22.1.8 -O2 | +2.0 % (+-2.6) | +1.8 % (+-4.6) | +0.2 % (+-1.4) | logs/053803-98-layout-ab-gate-clang.log |
  | pre-#94 vs #94 code c7de456 (control) | gcc 14.2 -O2 | +1.4 % (+-1.1) SLOWER | +0.4 % (+-4.3) | +0.7 % (+-3.9) | logs/053604-98-layout-ab-base-vs-prefix.log |
  | #94 code vs fix | gcc 14.2 -O2 | -1.0 % (+-1.1) | -1.5 % (+-3.0) | -0.8 % (+-1.4) | logs/053444-98-layout-ab-prefix-vs-fix.log |

  Verdicts beside each log (-verdict.log). Gate met: layout within noise of pre-#94 on all three sites. On this quiet
  host the #94 cost itself was +1.4 % on hackernews (#97 measured +2.4 % under load 4.1-4.7); fix vs #94 code is within
  noise with every median negative, so "the fix is faster than #94" is not claimed, only "within noise of pre-#94".
- **What the product compilers did.** -O2 -S of the #94 loop: clang 22 x86_64 (Linux and Windows builds) already kept
  the total in a register and spilled it only around the cold call; NDK clang aarch64 kept it in s9 (d8-d15 are
  callee-saved under AAPCS64). So the per-letter store was gcc's, the bench compiler's; the shipped builds were likely
  paying less than the bench showed (not measured on them). With the fix none of the three spill in the Latin loop.
- **Also.** tests/measure/layout_ab.py printed "gate PASS" for a log with no rows (a bench killed after its header by
  a SIGPIPE); a missing gate site now fails.

## #99: YouTube on the phone (m46): the page drawn shifted, discs, a pink bar; the ad stuck, A/V lag (2026-10-24)

Evidence: reports/phone/2026-10-24/ (the owner's screenshot, console and about:media), reproduced on the Linux build at
the phone's 412x915 under a private Xvfb (m.youtube.com/?app=m&persist_app=1: YouTube's own switch to its mobile site;
the Linux UA stays honest). PROGRESS.md "#99" has every log.

**What was wrong in layout and paint (proved: a red test each, then fixed).**
- *The blank left 40 %.* Not a shift: YouTube's side drawer, `position:fixed; left:-100%; width:70%`, white, z-index 2,
  is meant to sit wholly off screen (288 px wide at x -412). layout.c layout_deferred handed content_width_for the
  room right of the left inset (412 + 412) and content_width_for resolved the percentage against it: 70 % of 824 =
  576.8 px, right edge at 164.8 px, white over everything (the phone's 165 px). Percentages of an absolute or fixed
  box are of its containing block (CSS 2.1 10.2); only shrink-to-fit gets the room right of the inset (10.3.7).
  content_width_for now takes both.
- *Black and white discs and squares* over the topbar and every icon button: YouTube's touch-feedback layers
  (opacity 0 until a finger is down). Layout never emitted opacity (layout.h: OPACITY waits for the phone's painter).
  An opacity-0 box is now a stacking context whose drawing ops paint_reorder drops (with everything painted inside
  it, positioned descendants and visibility:visible children included); its LINK, CLIP and LAYER ops stay, and hit
  testing is a pass of its own, so it still takes taps as in browsers. Opacity strictly between 0 and 1 still paints
  opaque: that needs OPACITY in both painters (a follow-up).
  One exception: an opacity-0 box with a CSS animation (animation or animation-name not none) is painted. Pages fade
  content in with "opacity:0; animation: appear forwards"; animations do not run here, and hiding such boxes would
  hide that content for good, so they show as they would end. style.c reads those two properties for that alone
  (ComputedStyle.animated); CSS.supports still answers no for them.
- *A <video> under position:relative did not move* (found writing the above): op_size did not know VIDEO (36 bytes)
  and shift_items did not move it; the walk then read every later op 28 bytes off.
- *A grey square at the top left* (visible once the drawer was off screen): the drawer, which has
  transform: translateX(0px), holds a 12 px button at position:fixed; top:0; left:0. A transform (anything but none)
  makes the box the containing block of its positioned descendants, fixed ones included (CSS Transforms 1, 2): the
  button belongs in the drawer, off screen. ComputedStyle.transformed; layout_block pushes a positioned box for a
  transformed block and sets Layout.fixed_containing; a fixed box held by one is laid out and painted like an absolute
  box in it (no fixed layer). Not done: a translate() still shifts only what the box drew in flow, not its deferred
  (absolute, fixed) descendants, as before.
- *The pink bar over Subscribe*: YouTube's Lottie SVG keeps a pink layer under a mask whose content is display:none
  (an empty mask: nothing shows). We have no mask compositing; a mask that draws nothing now hides what it masks;
  under a mask with content the element is still drawn unmasked.
- Fixture: tests/fixtures/sites/youtube-watch-412.html (the watch page's DOM after its scripts, scripts removed, both
  stylesheets inlined; fresh profile, no account); test_youtube_watch_fixture lays it out at 412 px.

**The media half (the owner: the ad sticks on its first frame; "video and audio lag at the same time", 360p).**
- *The core thread is the media thread.* Page script, layout, MSE appends and the player's ticks share it; nothing
  else on it runs during one browser_run. Linux, YouTube watch page, ~1.5 min: longest run 904 ms, 25 runs over
  100 ms (about:media's new core-thread line; a 2-vCPU VM with other work running; the phone: not measured, slower).
  The phone's audio sink was AAudio's own buffer (blocking writes, 0.5 s asked for, the device may give less) filled
  by that thread: a run longer than the buffer starves it, and with the audio clock the picture stops with the sound.
- *Fix (proved on the fake NDK only):* the sink is an AAudio data callback pulling from a 4 s PCM ring the core fills
  whenever it runs (single producer, single consumer, atomics; the callback copies, applies the volume, counts
  underruns; no locks, no allocation, no JNI). The clock counts as held only ring frames handed to AAudio and not yet
  presented, so silence a short callback filled in is not counted. The volume moved into the callback through a new
  optional seam call, Platform.audio_volume (a 4 s ring would otherwise delay a mute 4 s); platforms without it keep
  the core scaling the PCM. Red: a 1 s core stall heard 24000 of 48000 frames (the device ran dry halfway); green:
  48000, no silence. Video during such a run still freezes (frames are shown by the core's ticks) and is caught up
  by skipping frames ("superseded" in about:media); moving presentation off the core thread (release at a time,
  MediaCodec's releaseOutputBufferAtTime, from a media thread) is the next step, not done.
- *The ad stuck on its first frame: not reproduced, not proved.* Linux plays the same ad -> content switch in one
  <video> (ASan build: a 6 s ad, then the content); once the ad sat at readyState 0 for 15 s because the page
  aborted its four SABR media requests ("IOException: Canceled") and went on to the content. On the phone a first
  picture was shown, so data came. The phone's numbers (744 pictures let go unrendered against 788 decoded, 582
  "shown") fit pictures handed to the platform and let go with render=false (MainActivity's Video.viewed false: no
  VIDEO item for that surface in the shown display list, or its TextureView not attached), but nothing here can tell
  that apart from the audio clock not moving. about:media now tells them apart (below).
- *about:media additions* (what to read while it is stuck): the platform line splits "let go unrendered" into no
  view / passed over / over the hold limit / flushed and counts rendered pictures; each sink shows its ring fill (ms
  of 4000), how often it ran short, AAudio's buffer and xruns; each element shows "clock running/stopped, moved N ms
  ago", the longest gap between ticks, how often audio ran dry, and superseded frames; the summary shows the core
  thread's longest run.
- Also seen on Linux, not fixed: after ~60 s of content YouTube showed "Something went wrong. Refresh or try again
  later." and emptied the element (buffered stopped at exactly 60.00 s, nothing in flight). The owner did not report
  it on the phone.
- **Measured.** Layout A/B (clang 22.1.8, base d50f47e vs 18ab2c6, 15 rounds x 21 first frames, base/new/base2; host
  load 3.5-3.9 with other lanes; phone not measured; logs/120051-99-layout-ab.log and its verdict): layout hackernews
  -1.7 % (floor +-2.0 %), wikipedia +2.4 % (+-3.8 %), kagi -1.5 % (+-1.0 %, not claimed as faster), totals within their
  floors: within noise, gate PASS. The opacity-0 drop works op by op only inside such contexts, so pages without
  opacity 0 pay one compare per segment. The page-load path gained two clock reads per browser_run; not measured.
  Speedometer 20/20. The 4 s ring is 1.5 MB of PCM per open sink at 48 kHz stereo (malloc'd at open, freed at close).
- **What the owner reads on the phone (about:media in another tab while it stutters or sticks).** The core thread line:
  a longest run in the seconds says page script holds the thread. The platform line, per sink: "ring N of 4000 ms"
  near 0 and "ran short" growing means the core could not keep up even with 4 s; "AAudio buffer" and "xruns" are the
  device's own. Pictures: "no view" growing while a video plays = the picture is decoded but the skin has no view for
  it (the TextureView/display-list path; the ad case if it is that); "passed over" = shown late and skipped. The
  element row: "clock running, moved N ms ago" with N growing = the clock is stuck (audio side); "longest gap between
  ticks" = how long the player waited for the core thread; "audio ran dry" = underruns the core saw.
- **Not done, with reasons.** Video presentation off the core thread (frames still freeze for a long run and are then
  skipped); a reproduction of the phone's 26 % drop ratio in the fake (it comes from the core's tick timing, not the
  platform); partial opacity; the ad stall's cause (no device; the diagnostics above are the way in); YouTube's
  "Something went wrong" after 60 s on Linux. Commits: 2150c36, 98b0f81, 7071ed7, 4b4531c, cda6274, ec0fddb, 18ab2c6;
  release m49 (APK) and m52 (Linux); m50 reserved and never built; no exe (m51 is #101's).

## #108: video pictures released off the core thread (owner 2026-10-24 "Queue", after #99; design written before code)

The problem, as #99 measured it: the core thread is the media thread. Page script, layout and MSE appends run on it, and
so do the player's ticks, which feed and drain the decoders, write the PCM and pick the picture (media_player.c tick:
pipe_feed, pipe_drain, write_pcm, present). YouTube's watch page held it 904 ms in one run on Linux; for that long no
picture changes, then frames are skipped to catch up ("superseded"). On the phone the 4 s AAudio ring (#99) keeps the
sound going, so the picture freezes while the sound plays on; on Linux the ~100 ms ALSA buffer runs dry too.

**Design: one media thread per process runs the pipeline; the media lock is the boundary.**
- *What moves.* The whole tick (feed, drain, the PCM ring and the sink writes, the clock, presentation, the element's
  ready-state ladder and timeupdate) runs on a media thread the core starts (JsProcess, process lifetime). It ticks every
  player of every page that has media, sleeps until the earliest due tick (condition variable with a deadline), and is
  woken by the core whenever the core changed something a tick depends on. Page script cannot block it: the core holds
  the media lock only inside media code (natives, the media task drain, appends, net answers, DOM hooks, page end,
  about:media), never while page script runs. Decoding moves with it, not only presentation: a picture released on time
  for a whole second needs that second's pictures decoded during it, and 1 s of decoded BGRA is 28 MB at 360p and 250 MB at
  1080p (or more output buffers than a hardware codec has), so decoding ahead cannot stand in for it.
- *Owners.* MediaResource still owns its decoders and sink; the media lock serialises every call on them. Most platform
  media calls come from the media thread (decoder_open/feed/output, audio_open/write, video_frame); a few still come
  from the core thread with the lock held, at the moment the element's state demands them (decoder_flush and audio_flush
  at a seek, audio_pause at pause, decoder_close/audio_close at a new load or the page's end, audio_position for
  currentTime). So calls on one decoder or sink never overlap, but may come from two threads, one at a time. That is
  the platform.h contract from now on, stated there; media_supports and media_status stay on the core thread.
- *What the media thread must not touch* (core thread, no lock): the DOM, the document arena, layout state, the JS
  context. So: (1) the media task queue (events, promise settlements) leaves the document arena for malloc'd memory
  under the lock, and the media thread wakes the core (Platform.wake) instead of setting page->requests; (2) the
  attributes a tick reads (loop, autoplay, controls) are mirrored into the player at creation and in
  media_attribute_changed; user activation is mirrored into MediaPage; (3) what a tick changes for drawing (has_frame,
  the natural size, the paused glyph) goes into the player and is copied into DocumentMedia, with the redraw, by the
  core in media_page_run (directly when the change is made on the core thread).
- *JS outside the lock.* The media task drain pops a task under the lock and dispatches events, promise settlements and
  the MSE hooks with the lock released, so a listener that runs for a second does not stop the pictures either.
- *Opt-in, and inline for the deterministic tests.* Platform.media_threaded = 1 makes the core start the thread (Linux,
  Android and Win32 skins; the host platform when a test asks). With 0 the same pass runs inline from browser_run as
  today: the virtual-clock media tests (test_media_element's 33, WPT on the JVM tools) stay deterministic. Optional
  Platform.media_thread_begin/end run on the media thread at its start and end (Android attaches it to the JVM;
  Windows could initialise COM there).
- *Clock and A/V sync.* Unchanged rules (#89: audio is the master; a frame shows when the clock reaches it; frames passed
  by the clock are dropped and counted); what changes is that the ticks keep running during page script. Stated bound:
  a shown picture's timestamp within one frame duration + 10 ms of the audio clock at the moment it is handed to the
  platform, page script running or not.
- *about:media.* Dropped frames split into "late" (out of the decoder already passed by the clock, or over the queue)
  and "superseded" (queued but a newer one was due by the tick); the longest gap between two pictures shown while
  playing; the media thread's line (threaded or inline, passes, longest pass).

**What each platform must do.**
- Android (media_android.c): environment() gets the JNIEnv of the calling thread; the media thread is attached in
  media_thread_begin and detached in media_thread_end (decoder_open calls the skin's videoSurface through JNI). The
  AAudio ring keeps one producer: audio_write comes only from ticks, now the media thread. Nothing else changes.
- Linux (linux_media.c, linux_platform.c video_frame): libavcodec and ALSA are used by one thread at a time; the ALSA
  writes now come from the media thread, so a core stall no longer drains the 100 ms buffer. video_frame copies into
  the skin's store under its lock from the media thread.
- Windows (#101, wmedia branch): win32_media.h already allows "a media thread tomorrow"; com_on_this_thread must run
  on every first arrival of a thread (the media thread opens decoders, the core thread may flush or close them), and
  media_thread_end can CoUninitialize. The WASAPI render thread is unchanged.

**Tests (red first, host, fake decoder and sink).** In threaded mode, real clock: a page plays a video and runs a 1 s
busy loop; the pictures handed to the platform during that second (count, longest gap, each one's timestamp against the
audio clock) against inline mode (today: none for the whole second). Seek during playback, a src change mid-play (the
ad -> content switch in one element), an MSE quality switch (a new init segment), pause/play: no picture from before a
seek or from the old source shown after it, events in spec order. about:media's new counts. TSan on the media suites.
Measured on Linux under a scripted stall (the same busy loop, frames reaching the skin per stalled second), phone: not
measured.

### #108 status: what landed against the design above

- **Files.** src/c/media_player.c (MediaRuntime: the lock, the media thread, its page list, the core's holds per kind;
  media_enter/media_leave on every entry point; one trampoline locks every native; run_page lets the lock go around page
  script; tick_players/media_pass; tick_busy; mirror_attributes; drawing_changed/drawing_sync; the malloc'd task queue),
  media_player.h (reports), platform.h (media_threaded, media_thread_begin/end, the threads contract), js_seam.{c,h}
  (media_process_end; js_process_media_due), browser.c (a tab's media runs when the media thread queued work for it),
  browser_about.c (about:media), media.c/media.h (the staged-marking search), media_fake.c (timestamps in the last
  pixel), host platform (media_threaded, the pictures record, the longest core run). Skins: jni_browser.c (phone:
  threaded, the media thread attached to the JVM at its start), linux_media.c (threaded), win32_platform.c (threaded,
  nothing decodes there until #101).
- **Changes from the design, and why.**
  - *The append's work runs with the lock let go.* The coordinator's case (a 30 MB append while a video plays) held the
    lock 6.2 s at first. Two causes: (1) track_buffer_mark walked every staged frame for every frame appended, so an
    append was quadratic in its frame count (90 000 frames: 7.1-7.5 s on the pre-#108 core too); staged frames in dts
    order (almost always) are now searched like merged ones: 84-121 ms. (2) Even then the parse and copy held the lock
    for that long. media_source_buffer_append and _remove now run with the lock let go (buffer_work_begin/end), and the
    attached player's ticks keep off its track buffers meanwhile (tick_busy: drain, present, write PCM, the clock held
    at the end of the range last seen; no feeding, no ready state). appendBuffer's copy of the bytes is outside it too.
    Holds left for an append: the bookkeeping around it, mostly the buffered ranges (sorted by pts over 90 000 frames):
    9-15 ms for 30 MB on the host, 6.2 ms longest on YouTube.
  - *The core is told when the media thread queued events* (js_process_media_due): browser_run runs a tab's media
    only when its timers are due, and the media thread's ticks are not the core's timers. Found on the Linux build
    (YouTube's timeupdate listeners never ran), red on the host (threaded_events_reach_the_page_on_time).
  - *Platform.media_status is called under the lock* (js_process_media_status): the media thread changes what a
    platform counts.
- **What #101 (branch wmedia, Windows) must change to merge** (mechanical): win32_media.h's "called by one thread at a
  time (the core thread today; a media thread tomorrow is fine)" holds as written: the media lock gives one thread at a
  time, but the thread varies (the media thread for open/feed/output/audio_open/audio_write/video_frame, the core thread
  for flush/pause/close/audio_position). (1) com_on_this_thread must run on the first arrival of *each* thread in every
  entry (not only at init): the media thread opens decoders, the core thread may flush or close them; MF and WASAPI
  objects are agile in the MTA, so either thread may use them. (2) Optionally plug Platform.media_thread_begin /
  media_thread_end: CoInitializeEx(NULL, COINIT_MULTITHREADED) at begin and CoUninitialize at end, so the media
  thread's COM lifetime is its own instead of "kept until the thread ends". (3) win32_platform.c already sets
  media_threaded = 1 (this branch); nothing else in the Win32 skin changes. The WASAPI render thread stays as it is.
  **Done in the merge with main** (#101 reached main while this item ran): (1) was not needed as such, (2) is it:
  win32_media_thread_begin initialises COM on the media thread through Platform.media_thread_begin. Without it the
  media thread's decoder_open made MF objects on a thread with no COM, because canPlayType's answer was cached from
  the core thread (red: test_media_windows media_thread_case "MF objects made without COM on that thread: 2", the fake
  now tracks COM per thread; green 64/0/0).
- **Measured.**
  - Host, fake decoder, real clock (test_media_element, -O1 zig cc; logs/125714-108-media-element-new.log): a 1 s
    busy loop in page script while a 24 fps video plays: pictures handed over in its middle 800 ms: inline (the pre-#108
    path) 0, longest gap 799 ms; media thread 19-20, longest gap 42-43 ms, worst |timestamp - audio clock| 1-2 ms over
    19-20 pictures (bound 52 ms). A 30 MB append while it plays: 83-98 ms, 2 pictures in its span, longest gap 42 ms,
    longest append hold 9.4-11 ms; on the pre-#108 core 7131 ms with one picture (logs/124355-108-red-media-element.log).
  - Linux, scripted stall A/B (ab-measure: A = m52, pre-#108; B = this branch; A, B, A2 x 5 rounds, 3 stalls each; host
    load 2.3-2.9 with a gate compiling; logs/125949-108-linux-stall-ab.log and -verdict.log): paints per second over a
    console line that holds the core thread 1 s (the call's window is ~1.25 s): A 9.6 (min 6.3), B 26.5 (min 25.2),
    A2 9.6; A/A floor -0.0 [-2.6, 2.2]; B - A +16.8 [15.4, 18.5], outside the floor. Phone: not measured.
  - YouTube on Linux (logs/131616-108-youtube-about-media.log): with the core thread's longest run at 836 ms and 16 runs
    over 100 ms, the element showed 1466 of 1469 pictures, 0 dropped, longest gap between pictures 50 ms; the media
    lock's core holds: append 624, longest 6.2 ms, p99 4.5 ms; other 54488, longest 4.7 ms; the media thread's longest
    pass 23.9 ms.
- **Found on the way, not fixed (pre-existing, same on the pre-#108 core).** (1) An MSE codec switch through changeType
  from mp4 to WebM (h264-frag, then vp8.webm at timestampOffset 2.083) appends no frames: buffered stays 0.083-2.083.
  (2) A representation switch reopens the decoder without draining the old one: the pictures it still held are lost
  (375 ms of pictures at the fake's 8-frame reorder queue, inline and threaded alike); draining before the reopen would
  keep them. (3) A buffered gap of 83 ms stalled playback for 1.2 s in the same test (the clock stops at a range's end;
  readiness counts the next range as reachable). (4) The Linux UA gets desktop YouTube on www.youtube.com unless
  app=m&persist_app=1 is passed. (5) TSan, test_browser: browser.c post() counts under the inbox lock while
  browser_counters() reads the counters unlocked (browser.c:103 vs :1618; a test reads them). (6) The host harness's
  HTTP client parsed a status line with no NUL after it (fixed in 9632d59, a harness bug TSan found).
- **Not done, with reasons.** Android and Windows are compiled, not run (no device by rule, no Windows); the phone's
  AAudio sink was already off the core thread (#99), its MediaCodec calls now come from the media thread. TSan covers
  the host suites that drive the media thread (media_element, about, browser), not the skins.
## #102: the double, misplaced caret in search boxes (owner's Windows m47 report, 2026-10-24)

- **Causes, as facts.** (1) Both raster skins drew a caret of their own for the page's focused field on top of the
  one the core draws with the text (layout.c draw_control): src/win32/win32_main.c build_field_caret (from #68, whose
  comment said "the page draws the value, the skin the caret") and its copy in src/linux/linux_main.c (#90). The core
  has drawn the caret since m5. The skin's was placed from the field's box with its own guesses: 3 px in instead of
  CONTROL_PADDING's 5, the text measured at 0.6 x the box height (clamped 10..20 px) instead of the control font
  (font-size x 0.8333), 0.2 x the height down. So it ran ahead of the text the longer the word: 7-10 px after
  "weather" on DuckDuckGo and Google live, 25 px on a 44 px search-sized field, 31 / 37 device px at 125 / 150 %
  scaling. Android never had it (its mirror EditText hides its cursor). (2) A click on the URL field did not blur the
  page's field (Ctrl+L did): the core kept it focused and kept drawing its caret and focus ring next to the URL field's
  caret. (3) The core's own caret sat at the box's top + CONTROL_PADDING, but add_control centers the text line in a
  box the page made taller than the line (CSS height): 9 px above the text in a 44 px box.
- **Fixes.** (1) The skins' function is deleted: one caret, the core's, drawn with the text it belongs to, scrolled,
  clipped and scaled with the page. ShownField.box stays (an IME window would be placed by it) with a comment that
  it is never a caret. (2) on_click's URL hit calls leave_field first, both skins. (3) The caret's top is the
  baseline less the control font's ascent: the line the text is drawn on, equal to the old value whenever the box is
  not taller than its line.
- **Scaling (hypothesis b) and page CSS (c).** Not causes of their own. raster.c accumulates the pen in float and
  places each glyph at the pen (Win32 drops only the quarter-pixel offset, under 1 px, no drift); the core's caret
  rect goes through the same device_x. Measured on Linux at Xft.dpi 120 and 144: one caret at ink_right + 1 device px.
  Page padding, text-indent and text-align move neither text nor caret (both start at CONTROL_PADDING): a fidelity gap
  (Chrome draws the text at the page's padding), not a caret bug. (d) one focused node per document: not seen.
- **Tests.** test_layout control_caret_on_text_line_in_tall_box; linux_smoke input_caret_one, input_caret_place,
  input_caret_url_blur (a 400x44 field in site/input.html, caret bars counted by tests/linux_smoke/caret_stats.py).
  Windows: compiled (windows_compile, build-windows.sh + check-windows.sh), not run: the Win32 change is the same
  deletion and the same one-line leave_field as Linux's.
- **Found on the way, not fixed here.** (a) Bing home on the Linux build: the textarea is laid out at page y 980 under
  a page-sized SVG, and after a click and typing the core thread ran at 100 % for minutes, console and commands
  unanswered, SIGTERM not enough (logs/094747-102-bing-hang-gdb.log, stripped stack). (b) Google's basic page: a
  click in the middle of the search input hits DIV.ds, its wrapper (document.elementFromPoint gives DIV.ds), so the
  field cannot be focused by clicking on Linux. (c) www.wikipedia.org answers 403 "Please respect our robot policy" to
  the Linux build's User-Agent.

## #101: video and audio on Windows: Media Foundation decoders, a WASAPI sink (2026-10-24, branch wmedia; design written before code)

The YouTube goal's Windows half: platform.h's media calls (#89) on Win32, in C over plain Win32/COM (no C++, no
WinRT). Nothing here can run (no Windows, no Wine on this VM); what is checked, and how, is at the end. #99 (main,
running) moves Android's sink to a PCM ring the device pulls from and makes the core's volume a sink call; this sink is
that model from the start, so the merge is a plug, not a redesign.

**Files.** src/win32/win32_media.{h,c}: the Platform media functions (decoders, sink, about:media's line) over a table
of the OS calls they make (WindowsMediaApi: mfplat's exports, CoCreateInstance, events, threads, the QPC clock) and the
COM objects those return. win32_platform.c plugs them (one-line forwarders) and keeps the frame store; win32_main.c's
paint draws VIDEO items from it. tests/fake_win32/ (headers declaring the few COM interfaces used, in mingw's C layout,
and fakes of an H.264-like decoder MFT, an AAC-like one and a WASAPI endpoint with a clock the test moves) and
tests/test_media_windows.c run win32_media.c on the host, as tests/fake_ndk does for media_android.c.

**Loading.** mfplat.dll is loaded at the first media question (LoadLibraryExW, system32 only) and its five functions
looked up, not imported: Windows N/KN editions ship without Media Foundation unless the Media Feature Pack is
installed, and a static import would stop the whole browser from starting there, not only video. Without it every
codec answers no and about:media says why. ole32 (COM) and avrt (MMCSS) are on every Windows and are imported.
COM is initialised multithreaded, lazily, once per thread that reaches win32_media (the core thread today; a media
thread #99 may add tomorrow), never by the skin elsewhere.

**Decoders: MFTEnumEx, synchronous software MFTs.** media_supports parses the codec string with mediacodec_type (the
same parser and refusals as Android: PQ/HLG are refused because this skin draws 8-bit SDR BGRA too), applies what the
Windows decoders document (H.264 Baseline/Main/High up to level 5.1; HEVC Main and Main 10; VP9 profiles 0 and 2; AV1
Main), maps the type to an MF subtype (H264, HEVC, VP90, VP80, AV01, AAC, MP3, Opus, FLAC; Vorbis has no Windows
decoder) and asks MFTEnumEx(VIDEO/AUDIO_DECODER, SYNCMFT | LOCALMFT | SORTANDFILTER) for it. The answer is cached per
subtype for the process. decoder_open activates the first MFT that takes the input type.
- *Not hardware, and why.* The hardware MFTs are asynchronous (an event model: METransformNeedInput/HaveOutput) and
  give D3D11 textures; drawing them here means a D3D11 device, a DXGI device manager and a staging copy back to memory
  for raster.c, none of which can be exercised on this VM. Not cheap, so not now. The Microsoft H.264 MFT decodes in
  software when no D3D manager is set (to 4096x2304 since Windows 8). Cost: CPU decode plus our conversion; not measured.
- *Input, per MF's rules.* H.264 and HEVC: the MFTs want Annex B with the parameter sets in band ("the decoder skips
  bytes until it finds a valid SPS and PPS"), so samples' length prefixes become start codes (mediacodec_annexb) and
  the avcC/hvcC parameter sets (mediacodec_setup's csd, already Annex B) go in front of every keyframe, so a flush or
  an MSE quality switch always lands on them. AV1: the av1C's configOBUs (the sequence header) in front of every
  keyframe that does not start with one. VP8/VP9: frames as they are. AAC: MF_MT_USER_DATA = the 12 bytes of
  HEAACWAVEINFO after its WAVEFORMATEX (payload 0 raw, profile 0xFE) + the AudioSpecificConfig, rate and channels from
  the ASC (MF wants them before SBR/PS) — the AAC decoder page's own example. MP3: rate and channels.
- *Opus, FLAC (and MP3's user data) are not documented.* MS documents the subtypes (Windows 10) but not what their
  decoders want in MF_MT_USER_DATA. Guessing wrong would be worse than saying no: YouTube picks Opus whenever
  isTypeSupported says yes, and a decoder that rejects every packet leaves the video silent or broken. So the first
  support question for these three runs a probe: for each candidate layout in turn (Opus: the OpusHead; the OpusHead
  without its magic; nothing. FLAC: "fLaC" and its blocks; the STREAMINFO body; nothing. MP3: nothing; the 12-byte
  MPEGLAYER3WAVEFORMAT tail) open the MFT with a synthetic config, feed packets we build (Opus TOC-only packets, a
  FLAC frame with a constant subframe and its CRCs, a silent MPEG-1 Layer III frame), drain, and keep the first
  layout that gives PCM. No layout: "no". The layout is the process's for that codec.
- *Output.* Video: the first available of NV12, I420/IYUV, YV12, P010; frame size, crop (MF_MT_MINIMUM_DISPLAY_APERTURE),
  stride (IMF2DBuffer::Lock2D's pitch, else MF_MT_DEFAULT_STRIDE), matrix (MF_MT_YUV_MATRIX, else 709 from 720 lines
  up) and range (MF_MT_VIDEO_NOMINAL_RANGE) read from the output type after every MF_E_TRANSFORM_STREAM_CHANGE, then
  mediacodec_picture_to_bgra (our converter, the one Android's byte fallback uses) into the decoder's BGRA buffer.
  Audio: float if offered, else 16-bit PCM; stereo if offered (AAC folds down 5.1), else mediacodec_pcm_to_float mixes
  down (WAVEFORMATEXTENSIBLE order is Android's). Timestamps: 100 ns units in and out.
- *Protocol.* feed: ProcessInput (a new IMFSample per sample: an MFT may keep a reference to its input) -> 0,
  MF_E_NOTACCEPTING -> 1 full; end of stream: MFT_MESSAGE_COMMAND_DRAIN, then outputs until NEED_MORE_INPUT -> 2.
  output: ProcessOutput into the decoder's own output sample (or the MFT's when it provides samples) -> 1; NEED_MORE_INPUT
  -> 0; STREAM_CHANGE -> renegotiate and retry. flush: MFT_MESSAGE_COMMAND_FLUSH. close: Release, the activation
  object's ShutdownObject.

**Audio: WASAPI shared mode, a ring the device pulls from.** audio_open makes the default render endpoint's IAudioClient
(shared, event driven, AUTOCONVERTPCM + SRC_DEFAULT_QUALITY so the engine converts our float rate/channels to its mix
format; 100 ms device buffer), a 4 s float ring, and a render thread (MMCSS "Playback"). audio_write copies into the
ring (single producer, single consumer, atomics, no lock); the render thread wakes on the device's event and moves
ring frames into the device buffer, applying the volume; when the ring runs short it adds silence for one period only
(a longer pad would delay the next real audio). So a core thread busy with page script for up to 4 s no longer stops
the sound (Linux measured runs up to 904 ms on YouTube, #99).
- *The clock* counts only ring frames, never silence: the render thread keeps the list of what it gave the device
  (ring runs and silence runs, by device frame), reads IAudioClock::GetPosition with its QPC time on each wake, and
  publishes {ring frames heard, their QPC time, ring frames queued right behind them} under a sequence counter. The
  position the core reads is that, carried forward to now by QPC at most 200 ms and never past the queued ring frames;
  it never goes back. Pause stops the client (the published clock stops with it); a flush bumps a generation the
  render thread acts on (Stop, Reset, skip the ring to the flush point), and until it has, the core reports the last
  position (frames dropped by a flush were never heard, as on Android).
- *Volume* is applied by the render thread from an atomic gain (win32_media_audio_volume), plugged as
  Platform.audio_volume after #99 landed (18ab2c6): the core writes unscaled PCM and tells the sink the gain. m51 was
  built before that, so there a mute was heard up to ~4 s late.
- *The device going away* (AUDCLNT_E_DEVICE_INVALIDATED: headphones out): the render thread reopens the default
  endpoint; the frames the old buffer held count as heard (the clock moves past them, that bit of sound is skipped).
  Switching the default device in Settings without unplugging is not followed (no IMMNotificationClient): a limit.

**Lifetimes and owners.** WindowsMedia is the skin's (App, process lifetime): fixed slots (16 decoders, 8 sinks), the
mfplat module, the support cache, counters, the last error; freed after the core thread ended (leftovers closed,
MFShutdown, FreeLibrary). WindowsDecoder: decoder_open to decoder_close (the transform, its activation object, the
output sample, the BGRA and PCM buffers). WindowsSink: audio_open to audio_close; its ring is malloc'd at open and freed
at close after the render thread was joined; the WASAPI objects belong to the opening thread until the render thread
starts, to the render thread while it runs (it replaces them after a device loss), and to the closing thread after the
join. The frame store (ShownVideo, under App.lock, one BGRA buffer per surface) lives until the core says the surface
is gone or the platform stops. about:media's platform line counts decoders, sinks and frames converted, opened and
closed: after leaving a page with video it must read "decoders 0 open", "WASAPI sinks 0 open".

**Verification here.** zig cross-compile with -Werror (windows_compile and the exe), the host suite media_windows on
the fakes (plus gcc ASan+UBSan, and TSan on a case with a real render thread), check-windows.sh: ole32 and avrt
imported, mfplat not imported but named for LoadLibrary. The owner's checklist is in the release notes and the result.

### #101 status: what landed against the design above

- **Files.** src/win32/win32_media.h (WindowsMedia, the decoder and sink records, WindowsMediaApi), win32_media.c (the
  codec table and Windows' documented limits, input types, output negotiation, the converters' plumbing, the probe,
  the sink's two sides, about:media, the real WindowsMediaApi under `#ifdef _WIN32`), the skin's forwarders, frame
  store (ShownVideo under App.lock) and video callback; tests/fake_win32/ (include/ stand-ins for windows.h, mfapi.h,
  mftransform.h, audioclient.h, mmdeviceapi.h... declaring only what win32_media.c calls, with the real GUID values;
  fake_win32.c: media types, samples, buffers with a 2D face, MFTs, activation objects, an endpoint, a client with a
  clock, events and threads as pthreads in threaded mode), tests/test_media_windows.c (suite media_windows).
- **Changes from the design, and why.**
  - *win32_media.h includes windows.h only.* The MF headers bring msxml.h, whose NODE_ELEMENT/NODE_TEXT enumerators
    collide with dom.h's in every skin file that includes both (windows_compile failed three files). The COM types are
    opaque struct tags there (mingw's tags), and only win32_media.c includes the MF and WASAPI headers.
  - *The GUIDs are defined in win32_media.c* (initguid.h first; mingw's DEFINE_GUID is selectany), so nothing links
    mfuuid or uuid: the brief's "mfuuid" import does not exist as a DLL, and mf.dll is not needed (no media session).
  - *`ahead` counts the frames the same wake queued* (found by a mutant that survived: the extrapolation cap was
    computed before the fill, so it was smaller than what the device held).
- **After the owner's m51 run on Windows** (2026-10-24; about:media screenshot reports/windows/m51-owner-about-media-youtube.jpg):
  YouTube played (Media Foundation and WASAPI work there) and stopped after ~40-60 s: reproduced on Linux with the same
  codec answers, a YouTube attestation cut-off, not this platform (PROGRESS "#101", its own item now). Three changes here:
  - *The H.264 MFT in low-latency mode* (CODECAPI_AVLowLatencyMode = 1, VT_UI4, Windows 8+): it otherwise may hold a
    whole DPB (16 pictures at small sizes) plus its decode threads, and the core stops feeding at 24 samples without
    output, so a picture could stay on its first frame ("25 in, 1 out" was seen; there it was a paused element, which is
    normal, but the margin was too thin to leave).
  - *A sink gets a device and a render thread at its first play*, not at open: the core opens a sink when an element's
    first PCM is decoded, also while it only preloads (YouTube's four search sounds held four WASAPI streams and four
    threads, never played). Until then only the ring exists.
  - *No device: the ring drains silently on the QPC clock* (a device is looked for every 0.5 s): with no speakers at
    play, or after the last device went away, the clock and the video go on instead of waiting for a device.
  - about:media's counts are process-wide: "decoders N open in all tabs", "WASAPI sinks N open in all tabs (M on a
    device ...)", each sink's state ("not played yet, no device", "on a device", "no device: playing silently"). The
    owner's "decoders 8 open" after YouTube emptied its element were w3schools' two paused videos in another tab (H.264
    320x176 + AAC 48 kHz each, the BBB clip) and YouTube's four preloaded sounds: no leak.
- **Threads, for #99's media thread.** Every seam function may be called from any one thread at a time: COM is
  initialised on the calling thread at first use, and video_frame takes App.lock and posts to the window. If #99 moves
  decoder calls to a media thread while about:media's status stays on the core thread, win32_media_status reads the
  decoder slots unsynchronised (display only): give it a copy under a lock then.
- **Not done, with reasons.** Hardware decoding (D3D11, asynchronous MFTs): see the design; software only.
  IMMNotificationClient (following a default-device change without an unplug). HDR (refused at canPlayType as on
  Android). Encrypted media (no CDM). Video still paced by the core thread: audio plays on through 4 s of page script,
  the picture waits for the next tick (#99's media thread would fix both skins). Every new picture repaints the whole
  window (the skin's one-DIB design): a cost at 60 fps, not measured. The decoders' own threading and the conversion
  (scalar C, ~2 Mpx per 1080p picture) are not measured: nothing here runs Windows.
- **Checked here** (Linux, no Windows): media_windows on the fakes (also gcc ASan+UBSan and TSan; 13 mutants of
  win32_media.c, each caught), windows_compile with -Werror, the exe linked by zig for x86_64-windows-gnu,
  check-windows.sh: ole32 and AVRT imported, mfplat/mf not imported but mfplat.dll and its six functions named (the
  same checks fail on m47, as they should).

**Owner's checklist (Windows).** Copy about:media's platform line at each step.
1. about:media before anything: "Media Foundation, software decoder MFTs (not loaded yet); decoders 0 open ...
   WASAPI sinks 0 open". Windows N without the Media Feature Pack: "Media Foundation unavailable: mfplat.dll not
   found ...".
2. A plain mp4: https://www.w3schools.com/html/html5_video.asp (H.264 + AAC), or a local file served over http (the
   core has no file:// scheme: `python -m http.server` beside a page with `<video src=clip.mp4 controls>`). Play:
   picture moves, sound in sync; about:media lists "Microsoft H264 Video Decoder MFT (NV12 WxH; ...)", the AAC MFT,
   pictures converted rising, "48000 Hz 2 ch: ring N of 4000 ms, ran short N".
3. An MSE page: https://nickdesaulniers.github.io/netfix/demo/bufferAll.html.
4. YouTube (www.youtube.com): load, play with sound, its controls over the picture, pause, seek; about:media's codec
   answers (H.264/VP9/AV1/Opus yes or no, Opus's probe layout) and the error log export either way.
5. Unplug headphones while playing: sound moves to the speakers, "devices lost 1".
6. Leave the page: "decoders 0 open", "WASAPI sinks 0 open"; anything above 0 is a leak.

## #100 notes: the owner's m46 console (sahibinden.com login, Facebook's PerformanceObserver), branch compat

Inputs: ~/projects/browser/reports/phone/2026-10-24/console-m46.txt. Fixture tests/fixtures/sites/sahibinden-login.* is a
RECONSTRUCTION around the four real scripts the log names: secure.sahibinden.com/login answers this host with Cloudflare's
403 challenge, and the newest archived logged-out copy is the desktop page. It reproduces the owner's three sahibinden
errors at the owner's exact positions on the pre-fix tree (PROGRESS.md "#100").

- **The selector was `[ng\:jq]`** (responsive.js:216:275 is AngularJS 1.8.2's jq(): `querySelector("[" +
  prefix.replace(":", "\\:") + "jq]")` for ng-, data-ng-, ng:, x-ng-). selector.c refused every backslash, so every page
  that loads AngularJS 1.x died in its bootstrap. Not one of the Selectors 4 features the brief guessed: CSS escapes (CSS
  Syntax 3 4.3.7). Now names and strings decode escapes into a 256-byte buffer in the SelectorList (only names that have
  one; the rest still point into the text), css.c copies those bytes into the arena with the parts, and css.c's scanners
  skip the byte after a backslash (`.font-\[Arial\,sans-serif\]` was split at the escaped comma). Same change: quoted and
  escaped text inside :is/:not/:has arguments (was refused), the i flag on every operator (was = only) and the s flag.
  Side effect worth knowing: Tailwind-style escaped rules in real sheets now apply (marginalia 209 `\:`, kagi-serp 152);
  they were dropped before.
- **'controller' of undefined (responsiveLogin 1:1): no browser change.** `responsiveApp` is assigned at responsive.js:537,
  after angular's IIFE threw; it goes away with the selector fix.
- **analytics:1.js 'length' of undefined: document.referrer did not exist.** `var g = document.referrer; ... 0 < g.length`.
  It is now the empty string on every document: no request here carries a referrer (no Referer header is ever sent,
  browser_fetch.c), and HTML says a document without one says "". Sending referrers (header and document.referrer per
  referrer policy) is a separate decision, not taken here.
- **OneTrust 'split' of undefined: navigator was frozen.** otBannerSdk.js:7:18983 writes `navigator.sayswho = ...` and
  reads it back at once; prelude.js returned Object.freeze(navigator), so the sloppy-mode write was dropped. None of the
  guessed properties. navigator and screen are now WebIDL-shaped: getters on Navigator.prototype / Screen.prototype over an
  ordinary extensible object with no own properties (challenge scripts treat own properties on navigator as tampering).
  Still frozen, same class, not touched: visualViewport, crypto, screen.orientation.
- **User Timing.** performance.mark/measure/clearMarks/clearMeasures, PerformanceMark (constructible) and
  PerformanceMeasure, getEntries* over the navigation entry plus marks and measures sorted by startTime, delivery to
  PerformanceObserver as a task and buffered replay; supportedEntryTypes is now mark, measure, navigation. Entries keep
  their fields in a WeakMap behind prototype getters; detail is structured-cloned once. The worker scope's own simpler
  copy (workerscope.js, #83) is unchanged: two realms, two copies, a shared module would mean a new entry in every
  module list (browser.c, Browser.java).
- **Found on the way: matches()/closest() read freed memory.** element_matches (js_dom.c) freed the selector string
  before matching while the parsed names pointed into it; QuickJS copies non-ASCII and concatenated strings, so the copy
  was gone. ASan red, now freed after the match.
- **Known, not fixed:** attribute names in selectors match ASCII-case-insensitively; HTML wants the selector name
  lowercased and compared exactly (a setAttributeNS("", "FOO") attribute must not match [foo]). WPT
  attribute-case/semantics.html shows it for i and, since the s flag parses, for s.
- **Measured:** WPT css/selectors + user-timing + performance-timeline 229 -> 277 tests, 3511 -> 4278 subtests, no test
  newly failing (the one subtest that went PASS -> FAIL is the vacuous [foo='bar' s] case above). Suites: PROGRESS.md
  "#100".
- **Facebook's "8H9JaCQIU3P.js:71:4234"** in the same console is #74's known site bug (MViewport never initialised), as
  the owner's log already notes.
- **Cost, measured (layout_ab, ab-measure; clang 22.1.8 -O2, base d50f47e vs this branch, 15 rounds x 21 first frames,
  base/new/base2, one other lane building, load 1.2-2.2 on 2 vCPUs; phone: not measured).** style_bench's "style" is
  layout_compute_styles, which parses the page's sheets on first use, so sheet parsing is inside it.
  | run | hackernews style | wikipedia style | kagi style | marginalia style | log |
  |---|---|---|---|---|---|
  | as committed (6052da0 + PROGRESS) | +1.7 % (+-2.9) | +4.5 % (+-2.3) SLOWER | +5.5 % (+-1.1) SLOWER | +7.1 % (+-3.3) SLOWER | logs/134805-100-layout-ab.log |
  | value test moved out of part_matches (noinline, cold) | +0.1 % (+-3.3) | +5.4 % (+-3.0) SLOWER | +5.5 % (+-3.5) SLOWER | +6.3 % (+-4.9) SLOWER | logs/135100-100-layout-ab-2.log |
  | matching_brace fast path (kept) | +1.6 % (+-5.4) | +6.8 % (+-4.7) SLOWER | +2.7 % (+-4.8) within noise | +5.4 % (+-4.8) SLOWER | logs/135701-100-layout-ab-3.log |

  Layout and hackernews stay within noise in all three. The sampler (pc_sampler, 300 wikipedia frames a side, one run
  each, logs/*-100-profile-wikipedia.log) put the largest single change in css.c matching_brace (449 -> 597 us a frame):
  the escape test made it four compares for every byte of every declaration block, the only scanner without the
  "kind 0: next byte" fast path. With that path it is 363 us (under the base), and kagi's style cost falls within noise.
  The noinline move of the i-flag value test changed nothing measurable: reverted, patch in
  reports/selectors/patches/100-folded-value-test-noinline.patch. Left, not explained: wikipedia and marginalia style
  +5-7 % (the sampler's next rows are the matching functions, compound_matches/part_matches/consider +50-60 us a frame
  each in single runs; a quick file bisect, logs/*-100-bisect-selector.log, pointed at css.c rather than selector.c but
  its spread is as wide as the effect). Neither page gained rules (same page arena and frame list sizes), so this is
  not more work done for a correct reason. **Not decided here:** escapes are what the sahibinden login (and Tailwind
  sites) need; whether the remaining 5-7 % on two pages is accepted or chased (as #97/#98 did for #94) is the owner's
  call.

## #103: about:config, the settings page (owner 2026-10-24: "yes about config page pls"; design written before code)

The desktop skins have no settings UI: the palette's site.* / config.set commands and config.txt itself are the way in.
about:config is the eleventh about: page (#84), made by the core in browser_about.c like the others, so every skin has it.

**What it shows.** For the tab it inspects (the about: rules: ?tab=N, else the tab active before): every row of config.c's
key table (name, description, type and choices, the scopes it takes, its default), the value in effect for that tab and
its site, and where that value came from: the key's default, a shipped entry, the user's global entry, a site entry for
the exact host or for the registrable domain (each user or shipped), or a tab entry. Resolution is config_value's own
(config.c), split into config_resolve returning the entry it found, so the page cannot disagree with what loads decide.
Then every site and tab entry grouped by site (shipped ones marked, not removable: they are overridden), the add form,
config.txt's path (or that this run has no files directory), whether config.bad exists, and the ERROR_CONFIG entries of the
error ring (what about:log shows for the file). search.template stays a secret (#86): shown as "set" or "empty", never its
text, and its field is never filled in. A filter box (a GET form: about:config?tab=N&filter=word, letters, digits and
". - _ :" only, 63 bytes) keeps the keys, entries and hosts whose text contains the word.

**Editing.** Every control is a POST form in the page: an enumerated key (on/off, or a choice) is one submit button per
choice, a text key is a field and a Set button; Reset (the user's global entry dropped), Remove (a site or tab entry
dropped), Add (host, key, value typed). The body is (op, scope, target, key, value); the handler rebuilds one line of
config.txt's grammar from it and hands it to config_parse_line, so the page accepts exactly what the file and config.set
accept and refuses with the same reason, which the page then shows. The edit goes through browser_config_edit (config.txt
rewritten by the writer, as the palette's commands do). The outcome is kept on the tab (tab lifetime, shown once) and the
page is made again in place (NAVIGATE_REPLACE of its own URL). Pages already open keep the settings they were loaded with
(#86) until reloaded; the page says so instead of reloading other tabs behind the user's back.

**How an edit is protected (the hard requirement).** Three facts, each with a test:
1. *No URL can change a setting.* The page's URL takes tab= and filter= only (parse_request ignores the rest), so
   whatever can make a tab load an about: URL (a typed address, back/forward, a restored session, about: links) can at
   most show the page. Links, location, redirects, form actions and <base> from web pages never get that far:
   url_resolve takes http(s) only. Frames, fetch(), XHR, images, scripts and sheets go through send_hop, which refuses
   anything but http(s). window.open is not defined; pushState checks the origin in the prelude.
2. *Only the page itself can submit an edit.* tab_poll_forms hands a POST to the about:config handler only when the
   tab's shown page is the about:config page this core made: show() records its page serial (js_tab_page_serial) from a
   flag start_about put on the load, and every other show clears it. Not the URL, not a field name: a web page posting
   the very same fields is an ordinary submission of a web page and goes where web pages' posts go.
3. *Nothing runs inside the page.* about:config gets no JavaScript engine (browser_decide_page: javascript, workers and
   the script cache off for it), so the only thing that can submit its forms is the user's own tap or key, delivered by
   the skin through browser_post_tap/edit/enter; the tab console cannot evaluate there either. Every string it shows
   (hosts, values, error messages) goes through write_escaped. No token in the forms: anything that could read the page
   to learn one could already submit its forms, and with no script inside and no way to frame or fetch it, nothing can.

### #103 status: what landed against the design above

- **Files.** src/c/browser_about.c (page_config, about_config_submit, about_is_config, the filter in parse_request, the
  error log line split shared with about:log), config.{h,c} (config_resolve; config_value goes through it),
  browser.c (browser_decide_page: no JavaScript, workers or script cache for about:config; url_host exported as
  browser_url_host), browser_load.c (PageLoad.about_config set in start_about; show() sets or clears
  BrowserTab.about_config_page), browser_tab.c (tab_poll_forms: the edit path, then NAVIGATE_REPLACE of the page's own
  URL through the inbox), browser_commands.c (about.config row, "settings" row; open_about_page shared). No skin
  changed: the page, its forms and the palette row are the core's, so Android, Windows and Linux get them as they are.
- **Where the protection lives** (each line a test in tests/test_about.c config_security_cases):
  browser_tab.c tab_poll_forms (`settings_edit = is_post && tab->about_config_page != 0 && tab->about_config_page ==
  js_tab_page_serial(tab->js)`), browser_load.c show() (the serial set only for a load start_about marked, cleared by
  every other show), browser.c browser_decide_page (the JavaScript override), browser_about.c parse_request (no edit
  fields in the URL), url.c url_resolve (http(s) only: links, location, form actions, redirects), browser_fetch.c
  send_hop ("not an http(s) URL": frames, fetch, XHR), the prelude's pushState origin check. Mutation runs
  (logs/102225-103-mutants.log): with the serial check removed, a web page posting the same fields to its own URL
  turned JavaScript off (about "passed 99 failed 15"); with the page given an engine, a line typed into its console
  clicked its own button and the edit went through ("passed 111 failed 3").
- **Changes from the design, and why.** The edit handler does not navigate itself: tab_poll_forms queues the redraw
  through the inbox like every form (a navigation inline would end the page whose tap is still on the stack). The add
  form lowercases the host before the grammar sees it (a phone keyboard capitalises the first letter; the grammar
  refuses uppercase on purpose, the file being what grep sees). Edits of a site entry the shipped text owns make a user
  entry beside it (config_tree_edit's rule); shipped entries offer no Remove.
- **Not done.** Live filtering as you type (the page has no script by design; the filter is a GET on Enter). Choosing
  the scope of a new entry other than site (tab entries come from config.set). Reloading the inspected tab after an
  edit: the page says the inspected tab was loaded under earlier settings instead.
- **Measured: the normal load path** (one 12-byte compare per page decision in browser_decide_page, one store per show,
  one compare per form submission). tests/measure/load_bench.sh A_KIND=core BEFORE_REV=d50f47e, 12 site fixtures, 15
  rounds of A, B, A2, 5 loads per site per process, gcc -O2 both sides, the same JVM; host load 1.7-2.3 on 2 vCPUs with one
  other lane; phone and Windows: not measured [logs/144027-103-load-ab.log, .verdict.txt]: first paint geomean B/A
  0.977 [0.950, 1.011] against the A/A floor 0.994 [0.966, 1.020]; complete 0.985 [0.956, 1.006] against 1.005
  [0.966, 1.030]; all 24 per-site rows within noise (floors 4.1-13.4 %). No cost shown; none claimed below the floor.

## #115: taps land on invisible things (owner's m49 on Kagi, 2026-10-24)

- **Cause, as read.** layout_hit_test (layout.c) reran layout and kept the last line item under the point, else the
  first block around it, with no regard to visibility or pointer-events (pointer-events was parsed nowhere). Positioned
  boxes are laid out after the flow, lowest z-index first (layout_deferred), so a hidden positioned menu over results won
  the tap. Kagi hides several menus with `visibility:hidden;opacity:0;pointer-events:none` (kagi-serp.2.css, the saved
  copy); its lens list itself is display:none until opened. Which element took the owner's tap is not confirmed: the
  logged-in results page is not ours to load, and in the saved copy no hidden box is laid out (a probe of every hidden or
  pointer-events:none box with a size found none).
- **Rules now** (CSS 2.1 11.2, CSS UI 4 pointer-events): a box that is not visible or says pointer-events: none is never a
  tap's target; both inherit, so a descendant that says visibility: visible or pointer-events: auto is. SVG's values
  (visiblePainted, fill, all...) act as auto for a box. opacity is not looked at: an opacity-0 box takes taps, as in
  browsers (#99). Paint order: every hit carries its layer (0 the flow, then one per positioned box in the order
  layout_deferred lays them out, which is z order); a higher layer wins whatever its kind, so an empty overlay above text
  (a backdrop) takes the tap; within a layer the old rules stand (the last line item, else the deepest block).
- **Not done.** Stacking inside a positioned box is still layout order (a z-index on a child of a positioned box orders it
  only among the deferred boxes, as layout_deferred does). Transformed and relatively offset boxes are hit where layout
  placed them before the shift is not checked here (the tests place absolute boxes only).
- **Measured.** Layout A/B (clang 22.1.8, base 0fdf6c6 vs 5e7b4cb, 15 rounds x 21 first frames, load 2.0, one other lane;
  phone not measured) [logs/163222-115-layout-ab.log + verdict]: every row within noise (hackernews layout +0.4 % +-6.6,
  wikipedia +0.3 % +-4.8, kagi -0.7 % +-1.2). The hit-test path itself is not timed by that bench (it runs per tap).

## #121: release m55 (APK), m56 (exe), m57 (Linux) after merging layout (#115) and wa (#114, #123)

- **Measured cost, kept (layout_ab, ab-measure; base 7a10e11 = main before the merges, new 4a5e8cf; 15 rounds x 21 first
  frames, base/new/base2; no other lane running, load 0.4-1.2 on 2 vCPUs; phone: not measured).**

  | run | hackernews style | wikipedia style | kagi style | marginalia style | log |
  |---|---|---|---|---|---|
  | gcc 14.2 (layout_ab.sh's default compiler) | -1.4 % (+-2.6) | -0.3 % (+-1.1) | +0.5 % (+-1.4) | -0.4 % (+-2.2) | logs/183939-121-layout-ab.log |
  | clang 22.1.8 | +0.7 % (+-1.4) | +0.4 % (+-0.7) | +1.1 % (+-1.2) | +1.5 % (+-1.1) SLOWER | logs/184255-121-layout-ab-clang.log |
  | clang 22.1.8, again | +0.4 % (+-1.5) | +0.2 % (+-1.0) | +1.5 % (+-1.3) SLOWER | +0.6 % (+-1.8) | logs/*-121-layout-ab-clang-2.log |

  Layout time is within noise on every page in every run, and the hackernews layout gate passes. Style on the two pages
  with the largest sheets per node (kagi, marginalia) is about 1-1.5 % slower in the clang runs. In each clang run one of
  the two pages crosses the floor, and the gcc run is within noise. My reading, not measured: #115 added pointer-events
  as a new inherited property, so every element's cascade does a little more. Kept: it is a one-property cost, about 1 %,
  on top of #100's 5-7 % on wikipedia and marginalia (NOTES "#100"), which is still undecided.
- Prelude A/B (two runs, logs/*-121-prelude-ab*.log): navigate within noise on example.com and google-home-tr. No cost
  from #123's timer intrinsics.

## #124: deepmind.google/blog/genie-4 crashes (owner, Windows m56)

- **Root cause: a frame navigated twice before its first document answered.** YouTube's iframe API sets the embed's src,
  then sets it again with `&playsinline=1` in a later task. load_frame made a second PageLoad for the same frame;
  frame_load_of matched an answer by frame and tab generation only, so both document answers reached the newer load. The
  second parse() pushed a script array sized for its own document while script_count still held the first document's
  count, wrote past the array into the load arena, and prepare_subresources then read a garbage script->text: SIGSEGV in
  url_data_bytes (gdb, logs/234835-124-gdb-run1.log). The older load never heard its answer and stayed in
  tab->frame_loads until the page died.
- **Fix.** Each frame load gets a per-tab number (PageLoad.frame_serial, BrowserTab.frame_load_serial); its document,
  sheet and script fetches carry it in FetchSpec.version (until now only images used that field), and frame_load_of
  matches it. A newer navigation of a frame destroys the frame's load still in flight, as a newer main navigation does;
  that load's answers then find nothing and are dropped. Test: tests/test_browser.c
  frame_renavigated_before_answer_newest_wins / _no_stale_load (SIGSEGV before, pass after).
- **Memory on that page (Linux -O2 build, 1100x800, no sound card, one run each; phone and Windows not measured).**
  RSS climbs to 1.14 GB at 30 s and levels at about 1.57 GB from 60 s; scrolling 200 wheel steps over 2 min adds 7 MB.
  No growth after the plateau within the 266 s watched (logs/235800-124-rss-fixed-sit-scroll.txt). about:memory at the
  same points (logs/235800-124-heap-fixed-sit-scroll.txt): JS heap 33.6 MB live of 320 MB (peak 38.6 MB), all arenas
  75.2 MB, decoded images 0. The rest is media: about:media (logs/000400-124-about-media-fixed.txt) shows 18 video
  elements, 14 VP9 1920x1080 decoders open and 13 playing, 101.8 MB of webm downloaded. Of the 13 playing, only the
  first is in the 726 px viewport; the other 12 sit 823-3339 px down and play anyway (the site's lazy
  loader starts them; we never pause an offscreen muted autoplay video, which Chrome does). Measured per player with a
  local page of N autoplay muted 1080p VP9 copies (2.7 MB file): N=1 127 MB, N=4 356 MB RSS at 45 s, so about 76 MB per
  playing 1080p player (libavcodec's VP9 frame threads, 3 per decoder, plus our BGRA picture and the core's held frames)
  (logs/000600-124-rss-{1,4}-videos.txt). 14 x 76 MB accounts for most of the 1.57 GB.
- **Not done (needs a decision).** The crash is fixed; the 1.5 GB plateau is not. Candidates, not measured: pause
  autoplay-muted videos while their box is offscreen and close their decoders (what Chrome does, and what bounds this page
  at the visible players), and/or decode with fewer frame threads. This touches media semantics (play/pause events the
  page sees), so it is left for its own item.

## #125: Wikipedia (desktop Vector 2022) looked unstyled (owner, Windows m56)

- **Finding: the CSS was never the failure.** Both `load.php?...&only=styles` sheets are fetched (200), parse to their
  last rule and apply (first and last rules of each checked with tests/probe_page.c and the saved copies). The HTML and
  its sheet links are byte-identical under the honest and the Chrome UA, so site.ua cannot change anything. The phone
  never showed this because a mobile UA gets en.m.wikipedia.org (Minerva skin, our wikipedia fixture); a desktop gets
  Vector 2022, which no fixture had.
- **What broke was layout, four separate causes:**
  1. `display: grid` was laid out as a block (style.c, "grid: block for now"). Vector's page is a grid with named areas
     (contents | article), so the article started below the whole contents list. Fixed: a grid subset (style.h
     GridStyle; layout.c layout_grid): explicit tracks with lengths, %, fr, auto, min-/max-content, minmax(),
     repeat(N | auto-fill), grid-template-areas, grid-template, grid-area by name or lines, grid-row/-column with numbers,
     negative numbers and span, auto-placement row by row, row and column gaps, align-self/align-items, stretch. Not
     done: named lines, dense, grid-auto-rows/-columns/-flow, justify-self/justify-items, auto-fit's collapsing,
     subgrid, baseline. A one-column grid of auto rows with auto-placed items takes a short path: each item laid out
     once, in order.
  2. A `<ul>`/`<ol>` with display:flex took the list branch in layout_block before the flex branch, so every Vector menu
     (Article | Talk, Read | Edit | View history, the user links) stacked one item per line. The "accoun/t" in the
     owner's screenshot is that column, too narrow for the word, plus our mid-word break of a word wider than its line
     (place_word: browsers let the word overflow unless overflow-wrap says otherwise; not changed here).
  3. The black box in the search field: Codex draws icons with `@supports (mask-image: none) { background-color:
     currentColor; mask-image: url(...) }` and keeps a background-image fallback under `@supports not (...)`. Every
     @supports but a leading "not" was taken as true, so the solid background drew without its mask. Now conditions
     are evaluated (not/and/or; a declaration is supported when the property is in our table; selector() true;
     anything else false).
  4. diff.wikimedia.org: wpDiscuz's Quill calls document.execCommand at DOMContentLoaded. execCommand and the
     queryCommand* methods now answer false (and "") as for unsupported commands; no editing commands are done.
- **Not fixed, still visible on the page:** the logo and wordmark are `<img src=*.svg>` (no SVG images: their alt text
  shows in a box); a `<button>` with element children is still one native box labelled with its whole text, so Codex's
  visually hidden label shows ("Toggle Production subsection") (layout.c is_atomic: only svg/img inside make a
  button lay out its content); the header still wraps under the logo because the search input is `width: 100%` and a
  percentage width counts as the whole unbounded width in max-content measures (content_width_for).
- **Linux only:** Wikimedia answers 403 ("respect our robot policy") to the Linux skin's TLS ClientHello (OpenSSL with
  ALPN http/1.1 only; `openssl s_client -alpn http/1.1` gets 403 too, without ALPN 200, curl 200). Windows (WinHTTP) is
  not affected. Not fixed.
- **Measured cost, kept (layout_ab, clang 22.1.8, base f8d58f2, 15 rounds x 21 first frames at 412 px, no other lane,
  load 0.5-1.1; phone not measured).**

  | run | hackernews layout | wikipedia (Minerva) layout | kagi layout | marginalia layout | log |
  |---|---|---|---|---|---|
  | A+B, before the one-column path | -0.1 % (+-3.0) | +2.5 % (+-1.6) SLOWER | +45.5 % (+-4.7) SLOWER | -0.1 % (+-3.0) | logs/012732-125-layout-ab.log |
  | A-D | +2.4 % (+-1.5) SLOWER | +4.8 % (+-1.8) SLOWER | +17.4 % (+-2.9) SLOWER | +2.3 % (+-3.5) | logs/013422-125-layout-ab-2.log |
  | A-D, again | +1.5 % (+-3.0) | +3.0 % (+-2.5) SLOWER | +15.3 % (+-4.7) SLOWER | +1.9 % (+-0.9) SLOWER | logs/013640-125-layout-ab-3.log |

  Style and total time are within noise everywhere in the last run. Hackernews's display list is byte-identical and its
  gate passed in two of three runs; the second run's +2.4 % did not repeat. Kagi (514 -> 604-639 us, display list
  identical) has four grids, one placed by line numbers (the general path measures each item's min- and max-content,
  then its height, then lays it out, as flex does) and three one-column ones (each item a sublayout instead of block
  flow). Wikipedia's mobile page now lays its flex lists out as flex. My reading: these are the price of laying grids
  and flex lists out as such, so they are kept.
- Prelude A/B for the execCommand stubs (logs/*-125-prelude-ab*.log): with six separate functions, "touched" read +4-6 %
  twice (floor 5.7-8.8 %, load 4.5 from other jobs); with one shared function, every row within noise. Kept the shared one.

## #126 open-slum.org's 32 sites on the Linux build (branch slum = main f8d58f2 + oom #124 + wiki #125)

Per-site table before and after: SITES-slum.md. Fixed, one commit per cause, each red then green:

| cause | sites hit | commit |
|---|---|---|
| no keydown/keypress/keyup ever reached a page (Enter in a field) | libgen.pw/.me/.xyz, randombook search; memoryoftheworld search | 1b70568 |
| a measured box dropped its nested blocks' right padding/border/margin (NEW/S) | libgen.bz/.gl/.la/.vg/.li | b012b98 |
| document.forms["id"] (named collection access) | libgen.bz/.gl/.la/.vg/.li | 18fbf87 |
| shadow-tree `<style>` never parsed or scoped | z-lib.gl/.gd | 3bf81f3, cf3b606 |
| no Element.outerHTML | z-lib.gl/.gd | c307991 |
| URL host not lowercased (Randombook.org blank) | Randombook.org | 0fdf159 |
| selector lists over 16 entries threw | software.annas-archive.gl | 4731448 |
| SVGAnimatedString missing | fmhy.net | b71b7ee |
| aspect-ratio unsupported | library.memoryoftheworld.org | a3e4dd3 |

Follow-ups (not fixed here; each needs a design or more than a day, or an owner decision):
- F1 WebSocket. DDoS-Guard's JS challenge (annas-archive search on all three mirrors) opens
  wss://<host>/.well-known/ddos-guard/mark/ws and fails with "WebSocket is not defined". A WebSocket client over the C
  network layer (framing, masking, close handshake, per-platform TLS) is a multi-day item.
- F2 DiamWall (z-library.sk, z-lib.sk, 1lib.sk, go-to-library.sk): the document and its chlb.lib script come back as
  HTTP 513 and the page stays blank. The worker did not dig into the challenge: curl probing of it was refused by the
  session's permission classifier as bot-check circumvention. Needs the owner to look by hand (phone/Windows).
- F3 Challenges that need a person's click: sci-hub's ALTCHA ("Are you a robot? No") after a DOI submit, Cloudflare
  Turnstile on welib.org/search. Not driven by the worker, same reason. Owner check by hand.
- F4 SVG as <img> (logos and icons on sci-hub, libgen.pw family, library-access.sk, welib): known since #125.
- F5 Lazy images (`loading=lazy`, opacity-0 until load): covers on memoryoftheworld and z-lib show as boxes.
- F6 software.annas-archive.gl's file tree stays empty with no console error after 4731448; cause not found.
- F7 libgen's search button label (icon font) and Bootstrap custom switches not drawn.
- F8 liber3.eth.limo: mnemonicToSeedSync -> pbkdf2 (main-es-a04f3513.js:211-212) runs during a React render and is
  stopped by the 20 s timer budget, then the app unmounts. Why it takes > 20 s in QuickJS is not measured (2048
  HMAC-SHA512 rounds should be well under that); measure the pbkdf2 call alone in a host bench first.
- No row was "TLS-refused on Linux": every host answered `openssl s_client -alpn http/1.1` like curl
  (logs/022258-126-curl-reference.log), so no Windows-only re-check is needed for that reason.

Measured cost (layout_ab, gcc 14.2.0, base c27de7b, 15 rounds x 21 first frames, load 4.8-6.0 from other jobs, so floors
are wide; phone not measured):

| run | hackernews layout | wikipedia layout | kagi layout | marginalia style | log |
|---|---|---|---|---|---|
| 1 | +0.0 % (+-5.9) | +0.2 % (+-4.3) | +1.1 % (+-1.3) | +3.0 % (+-2.0) SLOWER | logs/*-126-layout-ab.log |
| 2 | - | - | +2.2 % (+-3.1) | +1.3 % (+-4.4) | logs/*-126-layout-ab-2.log |

Every total within noise in run 2; marginalia's style +3.0 % in run 1 did not repeat. Kept, no cost recorded.

Prelude A/B for #126 (tests/measure/prelude_ab.sh c27de7b, clang 22.1.8, 15 rounds, load 3.3-3.8 from other jobs):

| tree | example.com navigate | example.com touched | google navigate | google touched | log |
|---|---|---|---|---|---|
| outerHTML setter defined in the prelude (4fb3237) | +5.2 % SLOWER | within noise | within noise | within noise | logs/*-126-prelude-ab.log |
| same, again | +6.6 % SLOWER | within noise | within noise | within noise | logs/*-126-prelude-ab-2.log |
| same minus that block (9 rounds, measurement only) | within noise (+-9.4) | within noise | within noise | within noise | logs/*-126-prelude-ab-variant-no-outer.log |
| setter native (51f58ed) | within noise (+-4.6) | within noise | within noise | +8.1 % SLOWER | logs/*-126-prelude-ab-3.log |
| same, again | within noise (+-4.5) | +5.2 % SLOWER | within noise | +3.5 % SLOWER | logs/*-126-prelude-ab-4.log |

Decision: the setter moved to C (51f58ed), which removed the repeatable navigate cost. "touched" (location.href + a new
MutationObserver) read slower in two of the last four runs and within noise in the other two; 51f58ed changes no code
on that path, so I read it as load drift, but it is not settled: re-measure on a quiet machine before release.
example.com navigation takes one more 64 KB page-arena chunk (1114112 -> 1179648 B) in every run, with or without the
outerHTML block: the prelude's additions crossed a chunk boundary on that page.

## #127 video.offscreen.pause (owner: "offscreen video pause should be config")

- **What it does.** about:config switch `video.offscreen.pause` (open it with ">settings"), default on, settable
  globally, per site and per tab. A <video> that plays only because of the muted-autoplay allowance (the autoplay
  attribute, or play() before any user gesture on the page) is paused while its layout box is outside the viewport;
  its decoders are closed and its decoded frames freed, and the last picture stays on screen. When its box comes back
  into view it plays again. src/c/media_player.c offscreen_check / offscreen_pause; the setting reaches the page via
  PageDecision -> JsPageFeatures -> JsPage.offscreen_video_pause and applies from the next load.
- **What the page sees.** Events it would not get with the setting off: `pause` (and its timeupdate) when the video
  leaves the screen, `play` and `playing` when it returns; `paused` reads true meanwhile. A pause() or play() from the
  page clears our mark, so its choice wins: a video the page paused stays paused when scrolled back.
- **Limits.** Top page only: a video inside an iframe is never paused this way (its box would have to be mapped through
  the iframe's). An element with no box (display: none) is left alone. Checked at most every 250 ms, on the core
  thread, with the layout pass getBoundingClientRect uses (js_page_node_box); no pass at all while no player is a
  candidate. The check's cost was not measured (hypothesis: one layout per layout change on pages with candidates, at
  most four a second).
- **Measured, genie-4 page, Linux -O2 dev build, 1100x800, no sound card, one run each, 150 s, load ~4 from other jobs
  (phone and Windows not measured):**

  | setting | RSS at 30 s | RSS plateau | videos playing at the end | log |
  |---|---|---|---|---|
  | on (default) | 848 MB | 850 MB | 1 of 16 | logs/055640-127-genie-rss-on.txt |
  | off | 981 MB | 1541 MB | 13 of 16 | logs/055945-127-genie-rss-off.txt |

  Off reproduces #124's ~1.57 GB. On, the plateau is 691 MB lower. It still stands at 850 MB, of which this measure
  cannot say how much is the 14 webm downloads (101.8 MB in #124), heap the allocator kept after the decoders were
  closed, and the page itself. Not split further.
- **Not done:** a setting for the decoder thread count. It would have to be passed to each skin's decoder open (Linux
  libavcodec, Windows Media Foundation, Android MediaCodec), so it is not cheap. Left out.

## #128 window resize lagged (owner: "our layout engine is a bit too slow, it lags behind on window resizing")

- **Bench.** tests/measure/resize_bench.c: a page parsed once and kept, 60 width steps 800 -> 1600 -> 800 px, each step
  styles + layout_document + a software paint of the first 800 px (raster_draw, box glyphs). A/B with
  tests/measure/resize_ab.{sh,py} (A, B, A2 rotation, bootstrap floor). RESIZE_BENCH_HASH=1 prints every step's display
  list hash; base and every change were compared on 12 sites x 60 widths and drew byte-identical lists. New fixture:
  tests/fixtures/sites/wikipedia-desktop (Vector 2022). Real skin: tests/linux_input.c `drag-resize` under Xvfb.
- **What was wrong (measured).** (1) Every width step was a full restyle: style_compute treated any new
  MediaEnvironment as "everything changed" (style 6.4 of 9.2 ms a step on mobile Wikipedia, 8.5 of 14.3 on desktop;
  profile: style.c consider/consider_bucket/match_rules, selector.c compound_matches/part_matches on top,
  logs/*-128-profile-wikipedia-desktop.log). (2) Nothing was coalesced: browser.c apply_viewport laid out every
  EVENT_VIEWPORT as it came, so a drag queued a layout per mouse move (60 events -> 60 layouts; desktop Wikipedia
  settled 347 ms after the last event at 16 ms spacing, 932 ms at 4 ms). (3) style_pseudo's binary search ran twice per
  element per layout pass (7 % of a desktop Wikipedia step once style was gone). The window does not show stale
  content or block on this host: the skin keeps painting the last list while the core works.
- **Fixed, one commit each:**
  - 810b3ee: same media results + no viewport unit read -> keep the styles;
  - e026b71: viewport dependence is kept per side (vw / vh), so a width drag keeps styles that only read vh;
  - 8d2b13f: a new width is laid out at the next frame, newest width only;
  - b6a298f: per-node pseudo bits.
- **Before/after, mean and median resize step** (tests/measure/resize_ab.sh a1f6662 vs b6a298f, clang 22.1.8 -O2,
  15 rounds, quiet host, load 0.5-0.7; logs/*-128-resize-ab-final.log; phone and Windows not measured):

  | page | median before -> after | mean before -> after | verdict (mean) |
  |---|---|---|---|
  | hackernews | 3280 -> 2612 us | 3267 -> 2638 us | faster by 19.2 % (floor 6.1) |
  | kagi | 3933 -> 1962 us | 3856 -> 2391 us | faster by 38.0 % (floor 3.7) |
  | marginalia | 5005 -> 2174 us | 4952 -> 2307 us | faster by 53.4 % (floor 0.7) |
  | wikipedia (mobile) | 9212 -> 2775 us | 9233 -> 3170 us | faster by 65.7 % (floor 1.4) |
  | wikipedia desktop | 15306 -> 6408 us | 14350 -> 6019 us | faster by 58.1 % (floor 0.8) |

  The mean is higher than the median where a step crosses a media query and still restyles fully. First-frame cost is
  unchanged (layout_ab vs a1f6662, every total within noise, gate PASS: logs/*-128-layout-ab-first-frame.log).
- **Left.** Kagi's #125 grid cost was not won back: kagi's layout part of a resize step is within noise of a1f6662
  (1076 -> 1040-1068 us; the 15-17 % first-frame grid cost from NOTES "#125" stands). Kagi's resize step is still 38 %
  faster overall because its restyle is gone. Remaining time per step is layout (1-4 ms) and paint (0.7-1.5 ms;
  raster.c blend_span fills on top). A partial restyle limited to the elements that read a viewport unit would help pages
  that use vw (none of the five here, once the sides were split); not done. Layout read +2.4-2.9 % slower on
  hackernews and mobile Wikipedia in the e026b71 A/B (floors 1.3-2.1) with no layout change. My reading is that style no
  longer warms the caches just before layout, but that is not measured. Resize text shaping and line breaking are not
  cached across widths (not a top cost in the profiles).

## #129 release gates on the merged tree (slum #126 + vidpause #127 + resize #128 over a1f6662)

- **Layout A/B** (tests/measure/layout_ab.sh, base a1f6662 vs 26e8ab3, clang 22.1.8 -O2, 15 rounds x 21 first frames,
  load ~0.9 = this job only; logs/131405-129-layout-ab*.log and 131540-129-layout-ab-2*.log): gate hackernews PASS in
  both runs. Layout is faster on three pages in both runs: wikipedia -8.2 / -9.0 % (floor 2.4 / 1.5 %), kagi -2.7 /
  -3.8 %, marginalia -2.3 / -3.6 % (b6a298f's pseudo bits). Style is slower: wikipedia +1.0 / +0.7 % (floor 0.7 / 0.5 %),
  kagi +2.0 / +1.7 % (floor 1.4 / 1.0 %) in both runs; marginalia +2.0 % (floor 1.5 %) once, +1.2 % within noise once.
  Totals within noise except marginalia once (+1.7 %, floor 1.7 %). Which merged commit costs the style time is not
  measured. Kept: the totals do not move and resize steps are 19-66 % faster (#128).
- **Prelude A/B, the row #126 left open** (tests/measure/prelude_ab.sh a1f6662, 15 rounds, clang, load ~0.9;
  logs/131617-129-prelude-ab*.log, 131724-129-prelude-ab-2*.log): navigate within noise on both pages in both runs
  (-0.6 / -0.2 %, +0.9 / -0.6 %; floors 1.8-2.6 %). "touched" (location.href + new MutationObserver) is SLOWER in both
  runs on both pages: example.com +4.3 / +4.2 %, google-home-tr +4.1 / +4.5 % (A/A -0.4 to +1.5 %), about 170 us per
  touched navigation. Settled: a real cost on this host, not drift. Page arena unchanged on the touched rows.
- Isolating it (variants of the merged prelude.js, same bench): without the SVGAnimatedString lazy getter, touched is still
  +4.8 / +4.3 % (logs/131807-...-variant-no-svganimated*); with the document.forms/images/... getters back to plain
  querySelectorAll (no addNamedEntries call), touched is within noise (-0.7 / +1.1 %) but example.com navigate reads
  +4.5 % SLOWER (logs/131835-...-variant-no-named-entries*). The bench never reads document.forms, so neither change's
  own work is on the measured path. My reading, not measured: the cost tracks the prelude's size or layout (a GC
  threshold or allocation boundary crossed inside the bench), not any one feature. Shipped as is; whether to chase it
  is the owner's call.

## #132 owner reports 2026-10-28 (branch owner1028)
- **Page height is the content's overflow, not the root box.** html, body { height: 100% } (Wikipedia Vector 2022)
  ended the display list's page height at the viewport. layout_block now notes the content bottom before a set
  height / max-height cuts a box (not inside an overflow clip) and layout_run takes max(flow, overflow), measured
  before the positioned boxes, which still do not lengthen the page. Measured: layout/style A/B within noise on all
  four sites, twice (logs/161929-132-layout-ab-1-verdict.log, logs/162050-132-layout-ab-2-verdict.log).
- **@scope is applied by rewriting selectors**: `:where(root) sel:not(:where(limit), :where(limit) *)`. Sharp edges:
  a limit outside the root also excludes; scope proximity is not modelled; an @scope without a root applies unscoped.
  deepmind.google keeps its whole component CSS inside @scope (abc-bridge) to (abc-legacy).
- **Form-control properties on custom elements**: the controls' getter-only form/elements/options/length live on the
  one element prototype (js_dom.c); prelude.js gives them a setter that makes an own property on non-owners, so
  `class X extends HTMLElement { ... this.form = f }` works as in browsers.
- Not fixed: icon fonts (Google Symbols / Material ligatures) draw their ligature names as text ("spa" for spark);
  Kagi's clipped logo and the box before "Turkey" (needs a logged-in results page); Linux skin still gets 403 from
  Wikimedia (TLS/ALPN, #125).

## #133 text selection and copy (branch select)
- **Where the user's selection lives: the skin, over the display list** (src/c/text_select.c, shared by the Win32 and
  Linux skins). A point is (TEXT item ordinal, byte offset); widths are the skin's glyph advances, the ones raster.c
  pens with, so hit tests and the highlight land on the drawn glyphs. Copying takes what is drawn: collapsed
  whitespace, '\n' between lines, ' ' for a gap between runs on one line. Chosen over a DOM-Range selection driven by
  the core because the display list already carries exact text positions, and mapping a point to a DOM text offset
  would need layout to keep source offsets through whitespace collapsing (it does not). Costs: list order is paint
  order (a positioned box's text joins a drag where its layer paints); a selection survives a new list only while its
  two end runs keep their text (text_selection_holds), so a page that re-lays out under the selection drops it.
- **Gestures**: press/drag, shift-press extends, 2 presses = word (letters, digits, non-ASCII bytes, _ and '),
  3 = paragraph (runs whose baselines step less than 1.8 em), Ctrl+A, Ctrl+C when the page has the keyboard. A release
  after a selection gesture is not a click, so links and fields only see plain clicks. Win32 adds SetCapture during
  the drag and a right-click menu (Copy, Select all). The highlight is #3390FF at 40 % blended over the drawn page.
- **Script copy**: execCommand('copy') fires the 'copy' ClipboardEvent (setData + preventDefault wins), else copies the
  focused field's selection or getSelection().toString(); navigator.clipboard.writeText resolves; reading is refused.
  Text goes JS -> JsPageRequests.clipboard_text -> browser_tab.c -> Platform.command "clipboard.write" -> skin clipboard.
  No permission prompt and no user-activation check (a page can write the clipboard whenever its script runs).
- **Not done, listed for later**: (1) selection inside a focused input/textarea: the skins' LineEditor still has only
  Ctrl+A (select all) and Ctrl+C copies the whole field; no shift+arrow or mouse selection inside a field. (2) Android:
  no long-press handles or ClipboardManager; the core sends clipboard.write to the Android skin too, which ignores it.
  (3) The user's selection is not the DOM's: getSelection() does not see it, selectionchange does not fire, and a user
  Ctrl+C does not fire the page's 'copy' event. (4) Selection is not extended by word/paragraph while dragging after a
  double/triple click (Chrome snaps to words). (5) Text in clipped boxes is selectable where it is clipped away. (6) The
  Win32 skin is compiled only (zig cross build), never run: no Windows or Wine here; the Linux skin was checked by hand
  and by linux_smoke.
- **Measured (prelude_ab vs b39b81b, two runs each, logs/175041/175140/175418/175438-133-prelude-ab-*-verdict.log):**
  example.com navigate +4.3 to +6.9 % slower (A/A within +-1.6 %), google navigate within noise or +1.8 %, "touched"
  -2.7 to -4.1 % faster on both pages. Without the execCommand change, navigate is within noise and touched is still
  about 4 % faster (logs/175242-133-prelude-ab-variant-no-execcommand-verdict.log). The slower number is only the
  first page loop of each bench process. Hypothesis, not measured: QuickJS's GC threshold falls in a different loop.
  Kept; whether to chase it is the owner's call.
- **Manual checks for the owner (Windows exe built from this branch; nothing here ran on Windows):**
  1. Drag across two paragraphs of a text page: blue highlight over exactly the dragged glyphs; Ctrl+C, paste into
     Notepad: the text with a line break between the paragraphs.
  2. Double click a word: only the word highlights; triple click: the whole paragraph. Ctrl+C after each.
  3. Click once, then Shift+click further down: the span between highlights.
  4. Ctrl+A on the page (no field focused), Ctrl+C: all visible page text in Notepad.
  5. Right-click on the page: menu with Copy (greyed when nothing is selected) and Select all; Copy puts the text on
     the clipboard.
  6. A plain click on a link still follows it; a click into a search field still focuses it, and Ctrl+C / Ctrl+V in
     the field work as before (whole field).
  7. A site's "copy" button (for example a code block's copy icon on GitHub or a docs site) puts its text on the
     clipboard.
  8. Drag-select, then scroll: the highlight stays on the same text; reload: the selection goes away.

## #134 downloads and the about page (branch downloads)
- **Navigations stream.** A download must be known before its body is in memory, so the document request is now a
  stream request (spec.stream = 1) and the core decides at the head (download.c download_reason: attachment, or a
  2xx type this browser does not show). A page's HTML is gathered in the fetch slot (malloc'd, doubling) and delivered
  whole at the end exactly as before; the core cuts it at FETCH_MAXIMUM_BODY_BYTES itself, where the platform used
  to. The navigation keeps its 15 s timeout (now between pieces rather than for the whole read, which is the stream
  semantics on every platform). A platform or fixture network that answers whole (browser_post_fetch_complete) still
  works: the head check then runs on the complete answer.
- **A download belongs to no tab** (OWNER_DOWNLOAD): closing the tab does not stop it; the browser closing does
  (download_shutdown: active ones fail and their partial files are removed). The navigation that turned into one
  stops like the stop command (load_stop): the page and URL on screen stay.
- **Files are the platform's**: download_open picks the folder and the first free "name (n).ext" with an exclusive
  create, so nothing is ever written over (the race between two downloads of one name is the file system's to
  settle). Names come from download_file_name, cleaned for every file system, and the skins clean separators again.
  Android has no download_open yet: the core buffers the body (up to 32 MB, else it fails with that reason) and calls
  download() whole, which saves to cache/exports and opens the share sheet (the m8.3 path). Streaming on Android
  (MediaStore or getExternalFilesDir) is a follow-up.
- **about:downloads?reveal=<id>** is an action inside an about: URL; the canonical URL drops it, so reload, history and
  a restored session never repeat it.
- Not done: no progress outside about:downloads (no chrome badge or toast), no cancel or retry, no resume of a cut
  connection (Range requests), downloads over 4 GB are cut by the uint32 body limit, Content-Length mismatches fail
  the download with a reason instead of keeping the partial file, and the Win32 path was compiled only (no Windows).

## #135 release gates on the merged tree (owner1028 + select + downloads on b39b81b)
- Layout A/B vs b39b81b, twice: every site and metric within noise (logs/*-135-layout-ab-{1,2}-verdict.log).
- Prelude A/B vs b39b81b, twice: navigate and example.com touched within noise; google touched 2.6-3.6 % faster; google's
  page arena reserves one more 64 KiB block (1179648 -> 1245184 B navigate). #133's branch-only example.com navigate
  +4.3-6.9 % did not reproduce on the merged tree (logs/*-135-prelude-ab-{1,2}-verdict.log). Measured on the 2-vCPU VM,
  no other worker running, load ~1.0.
- #122's script_cache flush flake under ASan: 2 of 3 reruns failed flush_returns_when_paused_mid_job on this tree;
  accepted as known for this release (brief).

## #113: owner's m51 error log, web compat (2026-10-29)

- **QuotaExceededError on AdSense pages is real exhaustion of the string pool**, not a mis-mapped status. On
  w3schoolsua's YouTube page (Linux, honest UA) the pool hit DOM_MAXIMUM_STRING_BYTES (128 MB) with 2679 nodes: 27132
  style-attribute writes, 134128265 bytes (avg 4943 B, largest 9969 B), everything else ~0.55 MB. AdSense resets ~200
  properties one setProperty at a time with !important; each call rebuilds the whole attribute (js_dom.c
  set_style_value) and document_set_attribute stores a new string (dom.c) while the old one stays until the page dies.
  The cost is quadratic in a normal CSSOM pattern. Not fixed: it needs a lifetime decision (reclaiming pool strings,
  or a declaration block that serializes the attribute lazily); a bigger cap only moves the wall.
- **XMLSerializer**: DOM Parsing's XML serialization, well-formedness not required: xmlns where an element's namespace
  differs from its parent's, " /" for void HTML elements, "/" for empty foreign ones, text and attribute escaping,
  template contents. No prefix generation: names are written as they are.
- **Console format specifiers**: the Console Standard's Formatter over log/info/warn/error/debug in the prelude, so the
  console and the error log (which keeps the first argument) both see the formatted message. %c's CSS is consumed and
  not drawn. %% is left as written (the standard does not define it).
- **Inline style as a declaration block (owner's choice (b), 2026-10-29; design written before code).**
  - *What exists.* element.style reads and writes the style attribute text: every setProperty parses the whole text,
    rebuilds it with one declaration changed and stores the result as a new pool string (append-only, page
    lifetime). AdSense's ~200 setProperty calls per element made that quadratic (above).
  - *Data* (dom.h, Document, page lifetime, page arena, nothing allocated until a script writes a style):
    `InlineDeclaration { name_offset, name_length, value_offset, value_length, value_capacity, important }`, names and
    values in the string pool; `InlineStyle { node, first, count, capacity }`, a run of declarations in one
    document-wide array (Document.inline_declarations); `node_inline_styles` maps node -> index + 1, grown to cover
    the nodes asked about, as node_controls does. A run that must grow and is not at the array's end is copied to the
    end with twice the room; the old run is garbage until the page dies (the attribute array's rule).
  - *Who owns the text.* An element is in one of two states. Text-owned (the default, and every element the parser
    made): the style attribute is the truth, there may be no block. Block-owned: the block is the truth and
    NODE_FLAG_STYLE_STALE (the free bit 128) says the attribute's text is behind it. Only CSSOM writes move an
    element to block-owned; any write of the attribute itself (setAttribute('style'), removeAttribute, the cssText
    setter, the parser, cloning into the element) drops the block and goes back to text-owned.
  - *The CSSOM calls.* setProperty / style.x = v / removeProperty: on the first one the block is made by splitting
    the current text into declarations (the splitter js_dom.c already has, moved to dom.c); then the declaration is
    replaced, appended or removed in the block, the element is flagged stale, its style invalidated, observers told.
    A new value overwrites the old one in place when it fits its slot (value_capacity), else takes a new slot of
    twice the size; the name is stored once per declaration. getPropertyValue / style.x read the block when there is
    one, without serializing. cssText's getter serializes this element; its setter is a text write (above).
  - *Serialization: only when text is read.* document_style_flush(document, node) turns a stale block into
    "name: value[ !important]; ..." (the format set_style_value writes today), stores it once in the pool and points
    the attribute at it (adding it if the element had none, removing it if the block is empty, as today), and clears
    the flag. Readers that may see a stale element flush first: getAttribute('style') and the cssText getter (this
    element); style_compute (every stale element, once per style pass, before any selector or cascade reads text);
    innerHTML/outerHTML, cloneNode, importNode, querySelector/matches/closest (every stale element of that document,
    a no-op when the stale count is 0); a MutationObserver's old value (this element, only when observers exist).
    Layout, about: pages and the cascade read text as before, always after style_compute's flush.
  - *The pool.* Per CSSOM write it grows by the value's size when the value does not fit its slot (0 when it does),
    plus the name once per new declaration, instead of the whole attribute; per text read of a stale element, one
    serialization. A script that reads the attribute text after every write (getAttribute or a selector query in its
    loop) still pays one serialization per write: that case is not made cheaper. Unreferenced pool strings are not
    freed (out of scope, owner).
  - *Measured* (w-d6b255): tests/test_js_dom.c test_inline_style_block, AdSense's reset (40 real + 160 custom
    properties, !important, 200 rounds = 40 000 setProperty on one element): before, QuotaExceededError (the 128 MB
    pool exhausted, as on the owner's page); after, the pool grows 9 591 bytes and nodes 39 -> 40. Layout A/B
    (clang -O2, 15 rounds x 21 first frames, rotating A/B/A2, host under load from one other lane;
    logs/*-113-inline-style-layout-ab.log): hackernews, wikipedia, kagi style, layout and total all within noise
    (largest effect +0.8 % against a +-1.9 % floor). Kept. Side effect, wanted: getPropertyValue no longer returns
    "!important" as part of the value (CSSOM). Not measured: setProperty's own cost on small styles, the phone.
- **missing-web-api** is now only for names browsers' windows have: src/c/web_api_names.h, 1322 names generated by
  scripts/gen-web-api-names.py from WPT's interfaces/*.idl (Window-exposed interfaces and namespaces, legacy aliases
  and factory functions, members of Window and its mixins). Regex-level IDL reading, good for names only. An
  undefined page function (getCookie) is still logged, as the js-uncaught it is. ECMAScript globals (Intl, JSON) are
  not in the list: QuickJS defines them, and the prelude's Intl is never missing.
- **The error log's header** names the User-Agent in effect for the global ua key and every site/tab override with
  the string it sends; it used to print browser->user_agent, the Chrome string, whatever ua said.
- **reCAPTCHA (3), not fixed:** recaptcha__en.js (release NhfdZHzre166o-vFZrWsq3yu, 1693:272) does
  `postMessage(PC, [L2.port2])` with a new MessageChannel's port, most likely from a worker (inference: in a window,
  Web IDL overload resolution as I read it takes an array second argument as the options dictionary, and our
  window.postMessage already reads it that way). Our worker and window
  postMessage accept only ArrayBuffers in a transfer list (DataCloneError "Only ArrayBuffers can be transferred
  here", logs/*-113-recaptcha-transfer-probe.log); MessagePort is a same-realm JS object (src/js/messaging.js). A
  transferable port needs ports entangled across realms and threads: a design (owner), not a local fix. The
  "TypeError: toPrimitive" at 1283:73 is `g[1] + W` on a caught value that is not an Error; which value fails
  ToPrimitive was not found (a DOMException, ours, converts fine in both page and worker); reproducing it needs the
  anchor frame running, which the owner opens by hand.
## #109 heap corruption on YouTube (Linux): libswscale writes past a tight BGRA block

- **Cause found.** src/linux/linux_media.c gave sws_scale a destination of exactly width * height * 4 bytes with a
  stride of width * 4 (convert_picture for video, decode_image for WebP). libswscale's x86 converters write whole
  pixel groups: 426x240 (YouTube's 240p) wrote 24 bytes past the block, 2x2 56, 424x240 32; 854x480 left its right
  edge unwritten. Sweep of 6930 sizes x yuv420p/nv12/yuv420p10 on this host (SSSE3, libswscale 8.3.100): 529 overran
  with width*4 rows, 498 with rows rounded to 32 bytes, none with rows rounded to 64 [logs/163507-109-sws-sweep.log].
- **Why ASan never saw it** (#99's one try, #109's 24-minute session): libswscale is not instrumented, so its stores
  into ASan's redzones are not checked. The guard is a test that ends each block at a PROT_NONE page
  (tests/test_linux_media.c, which includes linux_media.c whole and swaps its malloc/realloc/free). Any future
  conversion through a system library needs the same kind of test, not a sanitizer run.
- **Decision.** Rows SCALE_ROW_ALIGN = 64 bytes apart, SCALE_TAIL_BYTES = 64 spare after the last row, for both call
  sites; output->stride carries the padded stride (the core already copies by stride); decode_image closes the rows up
  in place because the core takes WebP pixels as tight rows. Cost: up to 60 bytes per row and 64 per picture, nothing
  measurable. AVX2/AVX-512 hosts were not measured; the tail is the margin for them, and the test runs on whatever host
  runs the suites.
- **Live evidence** (scratchpad repro: m.youtube.com watch page, the page's setPlaybackQualityRange('small'), glibc's
  checking malloc with big blocks kept off mmap): main's release 50b42ad28d9e died 3 of 3 times within 33 s
  ("malloc: top chunk is corrupt", signal 11 x2); this fix survived 2 of 2 runs of 8 min. Whether m48's crash and
  #101's SIGSEGV were this overrun is inferred, not proven: neither process left a stack.
- **Not reproduced / not a bug here:** Response.clone() of a streamed body at different paces, dropped or cancelled
  (#101's suspicion; test_fetch_clone_streamed_paces in web_globals stays as a guard, green before and after); the
  console ring at its 200 000-byte cap (20 000 fuzz rounds under ASan); swr_convert's PCM block (300 guard cases).

## #104: panels, phase 1 of 4: typed sources, one table visualizer, the panel tree from config (design written before code)

Owner 2026-10-24: RAD-debugger-style panels: any number of panels, each a source plus a visualizer; the default view
unchanged; the URL bar, console etc. placeable anywhere (later phases). The coordinator's reading of the RAD Debugger UI
is copied into reports/panels/READING.md (facts with file:line, inference kept apart). What this phase takes from it:
views are a name plus a rect; one table draws nearly everything; the panel tree is derived from config each frame into
an arena; per-view state is keyed by id with a last-touched frame; lookups that fail return nil, not NULL. What it does
not take: RAD's typed expression evaluator (src/eval + eval_visualization, 12 743 lines). Our sources are a fixed list of
named C functions; there is no expression language.

**Rows.** A row is a plain struct: name, value, kind (text, number, code, link, note, gone, edit), depth, flags (has
children, expanded, the inspected tab's own), a link (about: URL a row leads to), an edit slot (NULL: read-only) and a
key. The key is a hash of the parent's key and the row's name, so expansion survives a refresh that moved rows around
(RAD's EV_Key: parent hash + child id, not a pointer). Names among siblings are made unique by the source (DOM rows
carry their node number).

**Sources.** src/c/sources.c: `void source(RowSink *sink, const SourceContext *context)` per name, one table
(source_table: name, question, whether it looks at a tab, the function). Names: tab.dom, tab.layout, tab.displaylist,
tab.media, tab.timing, tab.log, config (tab-bound: the values for that tab's site), browser.tabs, browser.memory,
browser.fetch, browser.scriptcache, browser.workers, browser.downloads, sources (what about:about showed: the build, the
sources, the tabs). A source writes rows through the sink and never allocates on its own: `row_open` (a row with
children; returns whether the children are wanted), `row_close`, `row_leaf`. Values are printf formats the sink formats
only when the row falls inside the window, so an off-screen row costs a compare and a hash, not a snprintf.

**Row lifetime.** Rows and their strings live in the arena of whoever asked: a panel refresh resets a panel arena owned
by the Browser (Browser.panel_frame, frame lifetime: reset at the start of each refresh, nothing in it outlives the
platform call that copies the lists) and an about: page writes into its page load's arena as before. Not
Browser.frame: the page's own display list lives there until the next layout, and a panel refresh must not end it.

**One table visualizer, two outputs.** The sink keeps only the rows inside its window [first, first + capacity) and
counts the rest (RAD's EV_WindowedRowList: only visible rows are built). The walk itself still visits every expanded
row to count it: cost is O(expanded rows) compares, O(visible rows) formatting. For a panel the window is the rows that
fit its rect at its scroll position, and table.c turns them into a display list (layout.h's format: RECT, TEXT,
CLIP_PUSH/POP), so every desktop skin draws a panel with the raster code it already draws the chrome with. For an
about:X tab the window is 3000 rows from `from=` and table.c writes them as HTML: a row with children is a `<details>`
(open when the source opens it by default), a leaf a `<div class=row>`, each with data-name and data-kind for readers
and tests; an edit row writes the POST form about:config always had. So the about: URLs keep working as tabs, and their
look changes to the one table's. Lost in the port, on purpose: about:layout's wireframe (a second visualizer, phase 2's
to add as a special visualizer) and the per-page table layouts.

**Editable rows are config slots.** A row's edit slot is (op set/remove/add, scope, target, key): the same five fields
about:config's forms post. The HTML writer turns a slot into the form; the edit path (tab_poll_forms -> the page serial
check -> about_config_submit -> config_parse_line -> browser_config_edit) is untouched, so #103's protection holds and
its tests stay as they are. Panels draw edit rows read-only in this phase (phase 2: editing in a panel, through the same
slot and the same parse).

**Per-panel state.** Browser.panel_states: a fixed array (32) of {panel id, first row (the scroll), toggled keys (64, a
key whose expansion differs from the source's default), last-touched refresh}. Looked up by panel id each refresh,
touched when used; a state not touched for 64 refreshes (its panel closed) is reused, the least recently touched first.
Process lifetime, never written to disk (RAD keeps view state in memory too).

**The panel tree from config, each refresh.** Layout lines are config entries in a new scope, one per node:

    panel 1 layout 0 split-x 1
    panel 2 layout 1 page 0.70
    panel 3 layout 1 split-y 0.30
    panel 4 layout 3 view 0.5 tab.media active
    panel 5 layout 3 view 0.5 browser.memory

`panel <id> layout <parent> <kind> <fraction> [<source> [active|<tab id>]]`: kind is split-x, split-y, page or view;
parent 0 is the root's; the fraction is of the parent's extent along its axis. Why this and not an indented block:
#86's file is one self-contained entry per line, so grep, the edit path (config_tree_edit replaces the entry for the
same scope, target and key) and the file writer all keep working; a line of an indented block means nothing alone. The
nesting is there, as RAD's CFG_Node has it: each node names its parent's id, children in file order. The line is
validated for shape when the file is read (a bad line fails the parse with its number, as every other line); the tree
is not: it is derived each refresh into the panel arena (PanelNode: id, kind, rect, source index, tab id; first child,
next sibling as indices, never pointers), and what does not fit becomes nil: a node whose parent is missing is left
out; a view whose source name is unknown draws one "gone" row saying so; a view whose tab is gone draws "tab 7 is
gone"; a tree with no page leaf or no root falls back to the default (the page fills the area), so a bad hand edit can
never hide the page. Panel ids are numbers chosen by panel.add (the largest + 1); tab ids are not stable across
restarts (#86), so panel.add writes `active` unless a tab is named, and a named tab that did not come back shows "gone".

**The default view is unchanged.** No layout lines: no panel area is used, the skin draws exactly what it drew before.
The skin tells the core the area beside its chrome (browser_post_panel_area, CSS px); the core derives the tree, lays
the panel rects out in it, and sends Platform.panels (the page's rect and each panel's rect and display list); the skin
draws the page in the page's rect and posts the viewport for that size, as on a window resize. A skin that never posts
an area (Android in this phase) never gets a call.

**Refresh.** A panel's rows are rebuilt when the layout or area changes, after input to it, and every 250 ms while any
panel exists (a browser_run deadline). A list identical to the one last sent (same bytes) is not sent again, so a quiet
panel costs a rebuild and a compare, not a repaint. A refresh never touches the page: sources only look (the #84
rules), and the page relayouts only when its rect changes (a panel added, closed or the window resized).

**Input.** browser_post_panel_input(panel, kind, x, y, delta): a wheel moves the panel's first row; a click on a row
with children toggles it (the key goes into or out of the toggled set). The skin hit-tests only which panel; rows are
the core's.

**Commands.** panel.add <source> [active|<tab id>] (the palette lists the source names after the command), panel.close
[<id>] (none: the newest). Both edit config through browser_config_edit like site.* (config.txt rewritten). The chrome
stays skin-drawn in this phase.

### #104 status: what landed against the design above

- **Files.** src/c/panels.h (rows, the sink, sources, PanelState, PanelNode/PanelTree), src/c/table.c (row sink:
  row_open/row_open_id/row_leaf/row_close and the window; table_write_html; table_write_list), src/c/sources.c (14
  sources: source_table at the end of the file), src/c/panels.c (panel_state*, panel_tree_from_config, panels_rows,
  refresh/panels_run, panels_input, panels_add/panels_close), src/c/config.{h,c} (CONFIG_SCOPE_PANEL, the `layout` key,
  config_panel_parse: shape only), browser_about.c (now the wrapper: request, heading, page list, downloads' reveal,
  about:config's outcome/filter/edit path), browser.c (panel_frame arena, two posts, two events, panels_run as the last
  deadline of browser_run, browser_mark_chrome marks panels dirty), browser.h/platform.h (browser_post_panel_area,
  browser_post_panel_input, PlatformPanel(s), Platform.panels), browser_commands.c (panel.add, panel.close,
  about.tabs), src/host (records Platform.panels when a test enables it), src/linux and src/win32 (page rect, panels
  drawn after the page, clicks/wheel routed to panels), every build list (tests/run.sh, scripts/build*.sh,
  tests/build-site-probe.sh, tests/suite.sh, tests/wpt/build-lib.sh, tests/measure/*).
- **Sizes of what moved.** browser_about.c 2217 -> 554 lines; the page bodies became sources.c 1740, plus table.c 570,
  panels.c 554, panels.h 229. tests/test_panels.c 534 new; test_about.c's assertions rewritten to the table's markup.
- **Decisions, with where they live.**
  - Layout is config lines in a new scope, `panel <id> layout <parent> <kind> <fraction> [<source> [active|<tab>]]`:
    config.c config_panel_parse checks the shape when the file is read (a bad line fails the parse with its number);
    panels.c panel_tree_from_config derives the tree into Browser.panel_frame each refresh, children in file order,
    parents by id. Why lines and not an indented block: NOTES "#104" design.
  - Nil, never NULL: a node whose parent is missing or is a leaf is left out (no rect); an unknown source name keeps
    its rect and draws one ROW_GONE row (sources.c source_rows, index -1); a tab-bound source whose tab is gone draws
    "no tab N (closed, or it never existed)" (source_rows); no page leaf or no root is the default layout
    (panel_tree_from_config, the last lines).
  - Expansion keys: row_key in table.c (FNV over the parent's key and the name, or the parent's key and an id for
    row_open_id: DOM rows, media elements and downloads, whose names are formatted only inside the window).
  - The window: table.c row_take keeps rows [first, first + capacity); format_value runs only for kept rows. A
    collapsed row's children are not walked (the source sees row_open return 0).
  - about:X stays a tab: browser_about.c about_page runs the page's source with expand_all into a 3000-row window from
    from= and writes it with table_write_html; rows with children are <details> (open when the source opens them).
  - about:config's edit path is unchanged code (tab_poll_forms -> about_config_submit -> config_parse_line ->
    browser_config_edit); its forms now come from table.c html_edit for ROW_EDIT rows. #103's security cases are
    unchanged and green.
  - Default view unchanged: panels_run returns before any work when there are no layout lines and nothing was shown
    (one scan of the config entries per browser_run). Proven on Linux: the screenshot before any panel and after the
    last panel.close are byte-identical (tests/panels-screens.sh, cmp).
  - The config page's "loaded under earlier settings" note compares resolved values, not tree generations (a layout
    line is a new generation that changes no setting).
- **Changes from the design, and why.**
  - browser.tabs is a new source (the brief's example list); about:tabs shows it.
  - tab.log is not tab-bound (the error ring is the process's); the tab only marks its own entries.
  - Values are left-aligned in panels (no text measuring in the table: columns are clipped, not sized).
  - A panel's ROW_EDIT rows are read-only in this phase (drawn in link blue).
  - Lost with the per-page HTML: about:layout's wireframe (test layout_wireframe removed). A geometry visualizer is
    for a later phase.
- **Measured: a live tab.media panel beside a playing video** (tests/measure/panels_refresh.{sh,c}: host platform,
  virtual clock, the 2 s h264-aac.mp4 fixture looping, a 412x726 panel; per sample 20 ms of virtual time then one
  forced refresh timed with CLOCK_MONOTONIC; median of 101 samples per round, 15 rounds; zig cc (clang 22.1.8) -O2;
  host load 1.4-2.0 on 2 vCPUs with one other lane; phone and Windows not measured):
  - First run [logs/173407-104-panels-refresh.log]: 33 us at round 0 climbing to 84-85 us from round 4 on. Timing
    js_tab_media_runtime alone in the same rounds: 16 -> 61 us: the p99 of the media lock holds, a qsort of up to 1024
    samples per kind that fill during the first seconds of playback. Those rows are collapsed in a panel.
  - Decision, kept: js_tab_media_runtime takes a percentiles flag (media_player.c); tab.media asks for the p99s only
    when its "media thread" row is open. After [logs/173451-104-panels-refresh.log]: **20.7 us per refresh** (round
    medians 20.6-21.1 us, the floor this run gives: +-2 %), flat from round 0; a list of 21 rows, 3512 B, sent every
    refresh (the clock row changes). At the 250 ms cadence that is about 0.01 % of one core.
  - **It never relayouts the page:** layout_pass_count() and the host's presents did not move across 1515 refreshes in
    either run (0 and 0), while the video decoded 48 frames per round. tests/test_panels.c
    refresh_never_relayouts_the_page checks the same over 3 s with two panels; unchanged_panels_not_resent checks that a
    quiet panel is not sent again.
  - For scale: a tab.dom panel over Hacker News (821 elements, the default two levels open: 13 rows walked) costs
    31.8 us per refresh (31.7-32.3); its list did not change, so nothing was sent. Where those 32 us go is not
    measured (my guess: the walk counting all 821 elements for the counts row).
- **Measured: the page-load path with no panel** (what changed there: browser_run asks panels_run last, which with no
  layout lines scans the config entries once and returns; browser_mark_chrome sets one more byte). ab-measure via
  tests/measure/load_bench.sh A_KIND=core BEFORE_REV=ade2111 (the merge before #104), 12 site fixtures, 15 rounds of A,
  B, A2, 5 loads per site per process, gcc -O2 both sides, the same JVM; host load 1.4-1.8 on 2 vCPUs with one other
  lane; phone and Windows not measured [logs/181531-104-load-ab.log, .verdict.txt]: first paint geomean B/A 1.011
  [0.970, 1.034] against the A/A floor 1.008 [0.951, 1.041]; complete 1.012 [0.974, 1.039] against 0.992 [0.943, 1.036]:
  within noise. Two of 24 per-site rows crossed their floor (example complete +17.1 %, floor +-16.7 %; marginalia first
  paint +13.8 %, floor +-11.2 %); rerun alone, both within noise (example complete +2.0 %, floor +-10.3 %; marginalia
  first paint -3.6 %, floor +-14.8 %) [logs/184641-104-load-ab-recheck.log, .verdict.txt]. No cost shown; none
  claimed below the floors.
- **Not measured:** the skins' paint with no panel (the page is drawn by the same raster_draw call with left 0 and
  the full width; the added work is a loop over zero panels: my reading, no bench), anything on Windows (the exe
  compiles; nothing ran) or on a phone (Android posts no panel area and gets no panels).
- **Speedometer** (tests/measure/speedometer-suites.sh, fixture symlinked from the main tree): 20/20 "done true", 20 "no
  error" [logs/181531-104-speedometer.log].

### What phase 2 inherits from #104

- One table, two outputs (HTML for about:X, a display list for panels). Panels draw ROW_EDIT rows read-only: editing in
  a panel has to go through the same slot (RowEdit) and config_parse_line, and decide who may post an edit (the
  about:config page-serial rule does not cover a skin-drawn panel).
- The chrome is still skin-drawn; the URL bar and the console as visualizers (text field, console) are not written.
  The panel area is "below the chrome, above the console"; moving the chrome into the tree means the skin posts the
  whole window as the area.
- No resizing by drag (fractions come from config lines; panel.add writes 0.68/0.32 and halves a column), no filter or
  query per panel (RAD keeps one per view; about:config's filter is still a GET of its page), no keyboard focus in
  panels, link rows (ROW_LINK) are not followed from a panel.
- The refresh is timed (250 ms) plus dirty marks; a source that is expensive to walk (tab.layout and tab.displaylist lay
  the page out again into scratch every refresh) has no cheaper path yet: a "changed since" signal per source would let
  a quiet source skip its walk.
- The wireframe visualizer about:layout lost.
- Panel state is capped at 32 panels and 64 toggled keys each (the oldest toggle is forgotten past that).

## #111: YouTube stops at 60 s - the attestation verdict, window.open (2026-10-29)

Rules kept (owner's): honest User-Agent, standard APIs only, no spoofing, no forging/replaying/generating tokens, nothing
aimed at the challenge's checks, a handful of live loads (7 watch-page loads here), diagnostics only in a throwaway
build (out/c111, patch out/c111/diagnostic.patch: QuickJS logs each exception's first frame, AV1 refused like Windows
m51, GenerateIT's request/answer shape with every token-like run replaced by its length).

- **What decides the stop.** GenerateIT (POST /api/jnn/v1/GenerateIT) carries the challenge's response in both kinds of
  session (2979 and 1638 characters seen). The answer decides: a passing session got `[<integrity token>, 43200, 100]`
  and then sent the 89-byte PO token and played past 60 s; failing sessions got `[null, 43200, null, <fallback>]`, sent
  the 81-byte token from the first request to the last, and were cut off at 60 s (STREAM_PROTECTION_STATUS 3, #101).
  So the challenge runs to completion in this engine; the server withholds the token. Same binary, same machine, same
  UA, minutes apart: 1 pass of 6 sessions on 2026-10-29 (VP9 1/5, AV1 0/1; #101 on 10-24: 5/11 overall).
- **No client-side failure separates them.** Exceptions are the same in passing and failing sessions: the player's
  base.js:471, kevlar's caches.open("test-only") feature test (caught), kevlar's 'title' of null, and 3-6 TypeErrors
  inside the challenge's eval'd helpers whose program changes every session (so they cannot be lined up). The kevlar
  __dataHost error came and went independently of the verdict.
- **Verdict (mine, inference):** this is the server scoring what the challenge collected, not an exception or a missing
  call stopping the challenge. Finding which collected signal tips the score would mean reading the challenge program
  or trying variations against the server's verdict, which is aimed at the check itself; not done, per the rules. The
  owner decides what next.
- **window.open** (owner's m51 log, base.js:290 `a.open(b,c,d)`, receiver window) did not exist. Now HTML's window open
  steps as far as this browser has the parts: _self/_parent/_top navigate this tab and answer window; anything else is
  a new tab, only with transient activation (a tap in the last 5 s, TRANSIENT_ACTIVATION_MS, consumed by the open),
  answered with null (tabs are separate contexts: no WindowProxy reaches across, as with noopener); without activation
  it is a blocked popup (null, a console line). Gaps: keys do not count as activation (only taps set activation_ms);
  an empty URL (about:blank to write into) opens nothing; features are ignored. It runs only from click listeners on
  YouTube, so it cannot change the attestation (inference from the call sites; not measured).
- **Seen, not fixed (own item):** an uncaught exception never fires `error` at the window (js_seam.c
  js_report_exception logs it only; HTML "report an exception" fires an ErrorEvent at the global). Probe on
  about:blank: an 'error' listener does not run for `setTimeout(() => { null.x = 1 })`.
## #117: Turnstile's widget frame and its message-less "Uncaught TypeError" (2026-10-29)

Rules kept (#76/#87's): standard APIs only, the honest User-Agent (checked on loopback: the header was
`Mozilla/5.0 (Android 16; Mobile) Browser/0.117`), nothing aimed at the challenge's checks, three live loads of
sahibinden.com's public page, diagnostic copies of Cloudflare's files under out/c117 and never in the tree.

- **Why the message is empty.** The widget's inline script throws `new TypeError` with no argument from its own type
  assertions (9 sites in the copy fetched today: `typeof x !== "function"`, `"number"`, `"object"`, a
  `[object Uint8Array]` brand check). Our console keeps a native error's message, a frame's included, and prints a
  message-less error as "Uncaught TypeError" exactly as Chrome does (logs/205803-117-empty-message-probe.log). So the
  owner's line is one of those assertions failing and escaping the widget's VM, not a message we dropped.
- **Which ones fail here.** With a fetched session replayed offline and a diagnostic QuickJS that remembers the last
  property reads that found nothing, every failed assertion came right after a read of a standard function we did
  not have: Intl.DisplayNames, Intl.ListFormat, Intl.RelativeTimeFormat.prototype.resolvedOptions, console.dirxml,
  and SVGTextContentElement.getExtentOfChar. Here the widget's VM catches them; on the owner's (older, Windows m51)
  build one escaped. That the owner's uncaught one is one of these is inference: three live runs on this tree showed
  no uncaught error at all.
- **Fixed:** the Intl three (src/js/intl.js; ECMA-402's Intl.DisplayNames, Intl.ListFormat and Intl.RelativeTimeFormat chapters) and console.dirxml (Console Standard, "Logging functions"). Intl
  here has English data only, and the new constructors say so: resolvedOptions().locale is "en" unless an English
  tag was asked for, supportedLocalesOf keeps English tags only. DisplayNames has no names at all; ECMA-402 lets
  of() answer with the canonical code (fallback "code") or undefined (fallback "none") when a name is missing, so
  that is all it does, with the codes still validated. The older NumberFormat/DateTimeFormat/PluralRules/Collator
  still echo whatever locale was asked for while formatting with English-ish rules: a known lie, unchanged.
- **Not fixed, with reasons:**
  - getExtentOfChar (SVG 2, interface SVGTextContentElement): <text> is an SVGGraphicsElement here, with no SVGTextContentElement /
    SVGTextPositioningElement / SVGTextElement chain. getExtentOfChar answers with a glyph cell's box; without SVG
    text layout there is no true answer, and an invented rectangle is the kind of fake the rules forbid.
  - Console format specifiers (Console Standard, "Formatter": %s %d %i %f %o %O %c): the widget logs
    `console.log("%c%o", "font-size:0;color:transparent", error)`, a common way to see whether developer tools are
    reading logged objects; our console prints the specifiers raw and reads the error's stack eagerly. Implementing
    the Formatter is standard, but how eagerly the console reads logged objects is exactly what that line measures,
    so it is the owner's call, not a drive-by.
  - Observed, not shown to matter to the widget (logs/212158-117-webidl-placement-probe.log): Navigator.prototype's
    accessors appear only after `navigator` is first read (WebIDL, "Interface prototype object": it has them from
    the start); Performance's operations are own properties of `performance` instead of Performance.prototype
    members (WebIDL, "Operations"); Storage.prototype has no getItem/setItem/removeItem; Node.prototype.baseURI (DOM 4.4),
    navigator.plugins/mimeTypes (HTML, NavigatorPlugins), HTMLScriptElement.nonce (HTML, HTMLOrSVGElement) and
    crypto.subtle are missing.
- **Where the widget stands after the fixes** (offline replay, logs/211950-117-replay-ring-after-dirxml.log): one
  failed assertion left (getExtentOfChar); it posts init, requestExtraParams, translationInit, food messages and
  overrunBegin, sends its fo and eb POSTs and then waits on a streamed GET to brunhild.challenges.cloudflare.com/.../i/
  (404 offline; live, nothing followed it within 60 s and the page stayed on "Performing security verification").
  Whether that request answered live is not known: the probe records only whole answers.

## #122: script_cache's flush_returns_when_paused_mid_job under ASan was the test's timing

- **What failed.** "flush still waiting 2 s after the paused writer finished its job (writes then 1, at the end 3)",
  under ASan only, some runs and not others (#118 3 of 3, #116 none, #117 2 of 4, this item 1 of 14).
- **Why.** The test queued three 2 MB scripts with run_page on the JS thread while the writer was already compiling
  the first, then paused the writer 10 ms after starting a flush and gave the flush 2 s. When the writer had finished
  job 1 before that pause, the pause landed on job 2 and flush rightly waited for it; job 2 at nice 10 under ASan
  takes more than 2 s. The one caught failure showed exactly that: queued 1 and writes 1 at the pause, the writer
  running, the flush thread waiting on `idle` (logs/*-122-asan-diag-fail.log). The 13 clean runs all had job 1 in
  hand at the pause. flush and pause are correct; TSan finds nothing in the suite.
- **The test now drives the writer's states** instead of guessing durations: paused while queuing, unpaused until
  the queue shows job 1 taken, paused again, the precondition checked (job 1 in hand, nothing written), then flush
  must return with one write and two jobs still queued. Its only clock is a 60 s bound for a failing run. With the
  F12 fix reverted it fails ("flush still waiting after 60 s"), so it still guards what it was written for. One
  residual window, reported rather than hidden: if job 1 finished in the microseconds between seeing it taken and
  the pause, the precondition check fails with that said.

## #105: panels, phase 2 of 4: the desktop chrome into the core

The brief: the Win32 and Linux chrome (tab list, URL bar with the palette, toolbar buttons, console, find bar) become
core visualizers over sources; skins shrink to the window, input events, present, clipboard and IME; the default layout
is shipped config that reproduces today's chrome pixel for pixel. Done in two steps so the second one starts from a
single copy of the chrome instead of two.

**Step A: one chrome, in the core (src/c/chrome.{h,c}).** Before it, win32_main.c:72-1201 and linux_main.c:137-917
were the same code twice (diffed: only the hit enum's prefix and the key codes differed). Now:
- ChromeView (UI thread, window lifetime): focus, the URL / console / field editors, the palette's highlighted row, the
  list (one buffer grown by doubling, chrome_view_free) and the hit table. No threads, no locks: the skin still copies
  what the core shows (ChromeShown, ChromeSelect, the console text) under its own lock and hands chrome_build pointers
  to the copies while it holds it, exactly as paint() read them before.
- Editing keys are ChromeEditKey; each skin maps its own codes (linux_main.c edit_key: keysyms incl. the keypad;
  win32_main.c edit_key: VKs). The editor code is the old one, byte for byte.
- The URL field's Enter (address -> "navigate", a palette row -> its command) and the palette's Up/Down are
  chrome_url_enter / chrome_palette_move; the skin only posts what comes back.
- Hit kinds are CHROME_HIT_*; linux_bindings.h and win32_bindings.h keep their button tables (command names per hit)
  and include chrome.h, so test_browser's table check still covers both.
- Not moved, on purpose: scrolling (SCROLL_LINE and page keys), the page/panel rects (#104's page_rect), link hit
  testing on the page, text selection, clipboard and IME. Those are window or page concerns, not chrome.
- Proof that nothing moved on screen: tests/chrome-screens.sh (5 states x 4 sizes on a private Xvfb, fixed port so the
  URL text is the same) on the base binary twice is 20/20 byte-identical (the A/A), and base vs step A is 20/20
  byte-identical. Windows: compiles and passes check-windows.sh; not run (no Windows, no Wine here).

**Step B: the chrome as panels.** The tab strip, the toolbar (back/forward/reload, the URL field with its palette,
the console button) and the console are panel kinds; the default layout is shipped config; the skins post the whole
window as the panel area and draw each piece where the core put it.
- Layout lines gain three kinds, `tabs`, `toolbar`, `console`, and two size forms besides the share: `40px` (fixed)
  and `0.4,140px` (a share with a floor). config.c config_panel_parse; config.h has the grammar.
- The question the step A notes left, fixed bars vs fractions: px sizes in the same tree, not a fixed header the tree
  never sees. A header outside the tree would make "the URL bar placeable anywhere" (the owner's words) a second
  mechanism; a share ("0.057") would make the toolbar grow with the window. place() (panels.c) gives fixed children
  their px first, the shares divide what is left, a share under its floor is pinned to it, and the largest share
  takes the remainder as a subtraction so the last edge lands exactly on the split's edge.
- The shipped layout (config_shipped.c, ids 1-6): a column (tab strip 34px, toolbar 40px, page) above the console
  (0.4,140px). A closed console takes no room. chrome.c chrome_default_layout is the same arithmetic for the skin's
  first paint before the core answers (or a core with no config); test_chrome default_layout_is_the_shipped_layout
  holds the two equal as floats at 9 sizes x console open/closed.
- Layers: a user line with a shipped line's id replaces it in that line's place among its siblings (a taller tab strip
  stays on top). A tree that places no page or no toolbar is replaced by the shipped one (PanelTree.fallback), so a
  bad hand edit can hide neither the page nor the URL field. A second page or piece of a kind takes no room
  (claim(): the first met from the root wins). Removing a shipped line is not possible (config_tree_edit only
  removes the user's); a piece is left out by re-parenting it to an id that does not exist (`panel 3 layout 99 tabs
  34px`).
- Console room is its own flag on the area post: browser_post_panel_area(browser, width, height, console_shown).
  Not browser_post_console_open, which means "send me the console text" and which the Linux skin turns on for
  --console-file with the console closed: using it laid the page out 0 px tall at 333x211 in the first try.
- What the core sends: PlatformPanels.tabs/toolbar/console rects beside the page's, and laid_out (0: use the
  default). The rects are sent when they change; with no view open the panel refresh runs only on an area, console
  or config change (Browser.panels_layout_dirty), so a load's chrome changes cost one compare, as before #105.
- The pieces are drawn by the skin (chrome_build over ChromeFrame.layout), not as core display lists: what they show
  (the URL being edited, its caret, the IME's text) is the UI thread's and changes per keystroke.
- panel.add's first view turns the page's line into a split-x with the page's id, parent and size (the page and the
  column inside it); closing the last view puts the page line back, and when that equals the shipped line the user's
  line is removed instead (panels_close), so add + close leaves config.txt as it was.
- The palette opens upward when the toolbar is at the window's bottom and there is room above.
- Pixels: tests/chrome-screens.sh at 1280x800 1024x700 640x480 412x800 1200x657 333x211, base (f20ad54) vs step B:
  27 of 30 identical; B run twice: 30 of 30 identical. The three differences are 333x211 with the console open: below
  214 px of window the console used to start at 74 and run past the bottom; now it is flush with the bottom and
  covers the toolbar's last 3 px. tests/chrome-layouts.sh shows the moved pieces.
- Known: #104-era user layout lines with ids 1-6 now replace shipped lines (ids collide); such a file usually loses
  its toolbar and falls back to the shipped tree, hiding those views until panel.add rewrites the file (it removes
  the user's lines when the tree fell back). Android is unchanged (it posts no area). The find bar: none is drawn
  today (`find` is a command), so there was nothing to move.
- Cost, measured (tests/measure/chrome_ab.sh, clang 22.1.8 -O2, 15 rounds x A/B/A2, 41 x 20 000 chrome_build per
  process, 1280x800, 3 tabs, console alternating; host under load from other lanes, loadavg ~2): B = step B vs A =
  1a5a133 (step A). Layout recomputed per paint: B/A median 1.036, min 1.030, floor A2/A median 1.003, min 0.994
  [logs/002808-105-chrome-ab.log, .verdict.txt]: slower by 3.6 % (721 -> 747 ns per chrome_build). Layout held, as a
  skin does once the core answers: B/A median 1.038, min 1.038, floor 1.005 / 1.000 [logs/002910-105-chrome-ab-sent.log]:
  slower by 3.8 % (723 -> 750 ns). So the 27 ns is in chrome_build's rect arithmetic, not chrome_default_layout.
  Accepted: it is chrome, once per paint, and the page's load, layout and raster code is unchanged by step B (the
  layout.c/raster.c/browser_load paths are not in the diff; the page-load bench posts no panel area, so panels_run
  returns before any of the new code). The cost of a whole paint was not measured here.
## #110: half-transparent boxes: CSS group opacity

What CSS says (CSS Color 4, "opacity"): an element with opacity < 1 is a stacking context, rendered with its
descendants into an offscreen image as a whole and composited with that alpha; children that overlap inside it do not
darken each other. #99 dropped opacity 0; 0 < opacity < 1 painted solid because layout never wrote OPACITY.

- Where the group goes: around the stacking context's paint, as paint_reorder writes it (layout.c paint_segment). The
  context already holds everything CSS puts in the group (its own background and borders, negative z-index children,
  the flow, positioned descendants), in paint order. The group opens inside the clips the segment paints in and
  closes before they are unwound, and it wraps the context's own clip push and pop, so groups and clips nest in
  both painters. A deferred (absolute, fixed) context gets it after its ancestors' clips are popped, same place.
- How: PaintSegment.alpha (paint_segment_open: 255 for opacity >= 1, round(opacity x 255) otherwise); paint_segment
  adds two pieces the pass writes itself (PAINT_OPACITY_BASE + alpha, PAINT_OPACITY_END; the CLIP_POP written again
  was already one such piece) and counts them as inserted items. No new walk over the list: a page with no
  translucent box writes no piece and its list is moved exactly as before.
- Kept: opacity 0 drops the drawing ops (#99, PaintSegment.transparent), and no group is opened inside such a context.
  A box with a CSS animation paints opaque (no group), as the opacity-0 rule already let it: animations do not run
  here and pages fade content in from a low opacity to 1; a 0.2 snapshot of a fade-in is the wrong picture to keep.
- Painters: raster.c already drew groups (begin_group: a layer the size of the clip; desktop skins). Android:
  DisplayList.java parses kinds 11 and 12; PageView.onDraw opens canvas.saveLayerAlpha(null, alpha) and restores at
  OPACITY_END. tests/Screenshot.java (the Java2D reference the WPT runner and raster_diff use) draws a transparent
  layer per group and composites it with AlphaComposite.
- Not modelled: the group's layer is the clip's size (raster.c) or the canvas's (Android), not the box's bounds: a
  page with many translucent boxes pays a full-viewport layer each. Not measured on a phone.

## #106: panels, phase 3 of 4: editing the layout

The brief: split a panel, close it, move it to another side or into another panel as a stacked tab, resize by
dragging a split, move the keyboard between panels, reset to the default; the same source twice (two pages side by
side, each with its own URL bar); the layout in config.txt and about:config; the edge cases tested.

**One mechanism for every edit.** An edit takes the tree as shown, flattens it to one line per node in tree order
(panels.c Layout/LayoutLine: id, parent, kind, size, source, tab), changes that copy, and writes it back as the
user's *whole* layout in one config generation (browser_config_install: the old user layout lines removed, the new
ones added, config.txt written once). panel_tree_from_config tries the user's lines alone first, then #105's
layering (a user line replacing the shipped line with its id, in its place), then the shipped tree. Why whole: a
moved tab strip must come before what is right of it, and a shipped line's place in the file cannot say that. A
copy that equals the shipped layout (same kinds, sizes, sources and child order; ids not compared,
same_as_shipped) writes no lines at all, so undoing every edit leaves config.txt as it was (tested: closing the
last view, closing the second page, panel.reset).
- collapse(): a split or stack left with one child gives it its place (parent, size, position); the child keeps
  its id (a view keeps its scroll and expansion). flatten(): a split that lands straight inside a split of its own
  axis gives its children to the parent, when exact (shares summing to 1, no floor): this is what turns "a column
  holding a column" back into the shipped column after a second page closes.
- Not carried over by an edit: lines the tree could not reach (they were reported, see below).

**Grammar.** One new kind: `panel <id> layout <parent> stack <size> [<shown child id>]` (config.h). A stack holds
views only and shows one in its whole rect; the header draws every child's title in equal cells
(table_write_list's titles), and a click on a cell rewrites the stack's line (panels_input). Everything else is
#104/#105's grammar.

**Commands** (browser_commands.c; names are dotted words, the table's rule):
- `panel.split.right [<source>|page]`, `panel.split.down [...]`: the focused panel in two; no argument: a page
  splits into a page, a view into the same source. A view in a stack splits the stack. The new half is focused.
  Refused below 2 x PANEL_MINIMUM_SIZE (48 px) along the axis, for chrome pieces, past 4 pages, past 64 lines.
- `panel.close [<id>]`: a view, or a page while another exists (its own toolbar goes with it). The last page and
  the chrome pieces (tab strip, toolbar, console) do not close; the console says so and names panel.reset. No id:
  the focused panel when it can close, else the newest view (#104's meaning).
- `panel.move.left/.right/.up/.down [<id> [<beside id>]]`: to that side of the window, or of a second panel.
  Inserted into the root's own row when its axis matches, else a new split around the root (or around the
  "beside" panel). The size it takes is its kind's on the new axis: tab strip 200px across / 34px down,
  toolbar 40px (up/down only: a toolbar beside the page is refused), console 0.35,240px across / 0.4,140px down,
  a view 0.3; what was there keeps 1 minus the moved share.
- `panel.move.into <target>` or `<id> <target>`: a view into a view (a new stack) or a stack.
- `panel.focus <id>`, `panel.focus.left/.right/.up/.down`: the nearest focusable leaf (page, shown view,
  toolbar, open console) on that side, overlapping ones first; stops at the window's edge.
- `panel.reset`: every user layout line removed.
- Keys (linux_bindings.h, win32_bindings.h): Ctrl+Alt+arrows focus, Ctrl+Alt+Shift+arrows move, Ctrl+Alt+\
  split right, Ctrl+Alt+- split down, Ctrl+Alt+W close. Some Intel graphics drivers on Windows take
  Ctrl+Alt+arrows for screen rotation; not checked (no Windows here). Every command is in the palette too.
- The palette's BROWSER_PALETTE_LIMIT went 48 -> 64: the table is 56 rows now.

**Focus** is the core's (Browser.panel_focus, 0 = the live page), sent as PlatformPanels.focus with the pieces'
ids. The skin applies it when it changes (chrome_apply_focus: toolbar -> the URL field with the address
selected, console -> its input, a view -> CHROME_FOCUS_PANEL where Up/Down/Page/Home/End scroll its rows and
Escape goes back to the page). The skin tells the core about clicks into a page or the console
(PANEL_INPUT_FOCUS); a click in a view focuses it in the core directly. A click into the URL field does not move
the core's focus: that is where commands are typed, and `panel.split.right` typed there splits the panel the
keyboard was in before. The first focus the core sends is not applied (a new empty tab's URL field keeps the
keyboard). A focused view's header is tinted.

**Resize.** The core sends the seams: an edge between two shown siblings of a split, except beside a toolbar or
across a horizontal tab strip (their sizes are their contents'). The skin shows a resize cursor over one and, on a
drag, posts PANEL_INPUT_DRAG per motion with the pointer (window CSS px) and DRAG_END on release. Each motion is
a config generation that is not saved; the release saves config.txt once (tested: the file is unchanged mid-drag).
Two shares keep their sum; a fixed child gets its new px; each side keeps PANEL_MINIMUM_SIZE (or its floor). The
default layout has one seam, the console's top edge, while the console is open. Window resizes keep the shares
(tested at 1000 -> 2000 px: 0.7 stays 0.7).

**Two pages.** A layout may hold up to 4 pages, each with the toolbar of its column (build_tree: a toolbar
belongs to the first page under its parent, the nearest parent up; a second toolbar over the same page takes no
room). Which tab a page shows is runtime state, not config (Browser.page_panels/page_tabs): tab ids do not
survive a restart (#86). The live page is the active tab's; a tab switch to a tab another page shows makes that
page live; the others take the first tab no page shows, or none (a click opens one). `panel.split.right page`
puts the page's toolbar and the page in a column of their own and a new column (toolbar + page) beside it, with a
new tab at the same address, live and focused.
- **Decided, a limit:** only the live page is laid out and live. A page that is not live shows its tab's last
  frame (the skin keeps every tab's last list; ShownTab.kept_scroll_x/y) and a toolbar with its tab's address
  (PlatformTabLabel.url, new); a click on either makes it live, and it is laid out at its own width then. Why:
  the core lays out one tab at one viewport (browser.c apply_viewport: Browser.view_width/height; layout.c's
  viewport height is a static; run_frame lays out only the active tab). Two live pages need a viewport per tab
  through apply_viewport, run_frame, tap and key routing and the JS viewport: the page load and layout path,
  which this phase does not touch. Seen in the screenshot: the second page's first frame was laid out at the full
  width and is cut at the seam until it is clicked. A follow-up if the owner wants both live.

**Hand-edited errors** (build_tree's problems): a missing parent, a parent that is a leaf, a second root, a
stack holding a non-view, a line not reached from the root (a cycle), an unknown source, a duplicate piece, and
"no root / no page / no toolbar: the shipped layout is used". One ERROR_CONFIG entry in about:log per config
generation (panels.c refresh; tested: the same file read again for 2 s adds nothing). A line that does not parse
still fails the whole file (#86: config.bad, the defaults used, about:log), as before.

**about:config** shows a "layout" group (sources.c source_config): which tree is in effect (yours, whole / the
default with your lines in their places / the default because yours could not be used), every layout line with
whose it is and whether it is in effect, and the problems. Read only: the panel.* commands edit it. This
replaces #104's test `config_leaves_layout_to_panels` (the brief now asks for the layout in about:config).

**Files.** panels.c (tree: stacks, pages, toolbar ownership, seams, problems; refresh: ids, focus, other pages,
seams, one shape hash instead of the rects array; edits; input: focus, drag, stack header), panels.h,
config.c/h (stack), browser.c (browser_config_install/save, tab URLs in the chrome message), browser_internal.h,
browser_commands.c, sources.c (about:config layout group), table.c (stack header cells, focus tint), platform.h
(PlatformPage, PlatformSeam, PlatformPanels fields, PlatformTabLabel.url), chrome.c/h (ChromeLayout's ids,
others and seams; chrome_layout_from_panels, chrome_apply_focus; a vertical tab list when the strip is taller
than wide; other pages' toolbars and hits; seam hits), linux/win32 skins (other pages drawn, seam drags with
resize cursors, focus keys in a view, bindings, tab URLs), host platform (records the new fields),
tests/test_panels.c (edit_cases + stack tree cases), tests/test_chrome.c (test_panels_pieces),
tests/panels-layouts.sh (screenshots), tests/measure/chrome_ab.sh (A_FLAGS) and chrome_build_bench.c (the
layout by pointer).

**Measured, chrome_build per paint** (tests/measure/chrome_ab.sh vs 3a5443b = main 5cede0b's code, clang 22.1.8
-O2, 15 rounds A/B/A2, host under load from one other lane, loadavg ~1.5):
- First runs [logs/232708-106-chrome-ab.log, logs/232841-106-chrome-ab-sent.log]: B/A 1.043 / 1.046 median. The cause
  was the bench: it copied ChromeLayout per build (now ~1.1 KB with the other pages and seams; the skins pass a
  pointer). Moving tab_urls to the end of ChromeShown changed nothing (1.051, 8 rounds
  [logs/233021-106-chrome-ab-sent-urls-last.log]); kept there anyway.
- Bench fixed to pass the layout by pointer, layout held as a skin holds the core's answer
  [logs/233056-106-chrome-ab-sent2.log + .verdict.txt]: B/A median 0.994, min 0.997; floor A2/A 1.002 / 1.002: not
  slower (0.4-0.6 % faster, a layout effect, not claimed as a gain).
- Recomputed per paint (only before the core's first answer), after replacing chrome_default_layout's memset of
  the whole struct with the six fields [logs/233136-106-chrome-ab2.log + .verdict.txt]: B/A median 1.009, min 1.011;
  floor 1.004 / 1.005: slower by ~0.5-1 % (7 ns). Accepted: it lasts until the first Platform.panels.
- Page load: not measured. The page's load, layout and raster files are not in the diff; send_chrome adds one
  history lookup per tab per chrome message; panels_run still returns at its first compare with no view and no
  second page (the shape hash is computed only in refresh, which the default layout runs only on an area,
  console or config change).

**Pixels.** tests/chrome-screens.sh at 1280x800, 640x480, 333x211, base (3a5443b) vs this tree
[logs/232411-106-screens.log]: 12 of 15 byte-identical; the 3 that differ are the palette for ">re", which now lists
panel.reset (a new command) in its rows. tests/panels-layouts.sh [logs/232534-106-layouts.log] shows the URL bar at
the bottom, the console on the right, a vertical tab list on the left, all three at once, two pages, views split
and stacked, a seam dragged with the mouse (tests/linux_input.c drag) and the reset; PNGs in
out/panels-layouts-106 (looked at).

## #113 (7) and (8): HTML run as script, and w3schools' covered video (2026-11-03)

- (7) What ran the doubleclick output=html answers as script. Reproduced on Linux with a local server
  (scratch, not committed): the m51 line's shape, "<frame or page URL> native | SyntaxError: unexpected token in
  expression: '<'", comes from two paths, both inside the document whose URL the line names: a script-inserted
  `<script src>` whose answer is HTML (prelude's scriptInserted -> net.js fetchScriptText -> evalScript, the stack's
  only frame is "evalScript (native)"), and a `document.write('<script type="text/html">...')` template, which
  documentWrite evaluated whatever its type. A parser-inserted `<script src>` with an HTML answer throws the same
  error, logged without the "native" source. The live AdSense page on 2026-11-03 did not throw it (ads differ per
  request); the ad answer fetched once (text/html, X-Content-Type-Options: nosniff, 425 KB, 7 inline scripts) runs
  without a SyntaxError in tests/probe_page. So which script fetched an output=html URL in m51 is not known; what is
  known is that nothing stopped it.
- What the standards say. Fetch's main fetch blocks a script-destination answer whose MIME type is audio/*, image/*,
  video/* or text/csv ("should response to request be blocked due to MIME type?"), and, under
  X-Content-Type-Options: nosniff (first value), any type that is not a JavaScript MIME type ("... due to nosniff?").
  A blocked answer is a network error: the element gets `error`, nothing runs. doubleclick sends nosniff with its
  text/html, so this alone stops the m51 case. Without nosniff an HTML answer still runs and throws, as the spec
  says; Chrome's ORB would block cross-origin HTML there too; ORB is not modelled here.
- Done: browser_load.c script_blocked_by_type (parser scripts, main page and frames); net.js fetchScriptText's
  isJavaScript argument (script-inserted scripts; the prelude passes its javascriptTypes list; link stylesheets pass
  none and are unchanged: style's nosniff rule (text/css) is not applied anywhere yet); documentWrite runs only a
  classic-typed script. Still open: document.write'd `<script src>` and modules are not loaded at all, and a write
  into another document (a frame's `document.open(); document.write(...)`, which this ad does) is dropped.
- (8) w3schools.com/html/html5_video.asp "does not play". On Linux the video decodes (readyState 4, mp4 H.264) and
  plays to its end on a click; the page around it was the problem: everything under the subject bar was the
  footer's dark #282A35. w3.css lays the page out with floated columns in rows that hold them by the clearfix idiom
  (`.w3-row:after{content:"";display:table;clear:both}`). layout_pseudo dropped a pseudo with empty content, so
  the rows were 0 px tall and #footerwrapper (its dark background 6344 px tall) started at the page's top, under
  the sidebar and main column; its background ended up over them. Fix: a block-level ::before/::after with clear
  moves the line below the floats on its sides, as a block with clear does (layout.c layout_pseudo); the pseudo
  still gets no box of its own. Why the footer's background painted above the floats rather than below them (CSS
  paints block backgrounds before floats) was not traced: a 3-element version paints in the right order, and with
  the rows holding their floats the overlap is gone. detectIncognito's throw is flashb.id's ad script; unrelated.
- Seen on the way, not fixed: the subject bar (#subtopnav, `white-space: nowrap` with inline-block links) wraps to
  four rows instead of one scrolling row; `Node.insertRow is not a function` from Google CSE on w3schoolsua.

## #139: uncaught exceptions fire the window's error event (2026-11-03)

- Found by #111: js_report_exception (js_seam.c) only logged an uncaught error. HTML "report an exception"
  (webappapis.html#report-an-exception) fires an ErrorEvent at the global (message, filename, lineno, colno, error,
  cancelable), and when it is cancelled, the user agent does not report the error to the developer console.
- Now js_report_exception (src/c/js_seam.c:512) first calls the prelude hook reportException (src/js/prelude.js:3564).
  The hook builds the ErrorEvent: message "Uncaught " + the error, and filename/lineno/colno from the first stack frame with
  a URL, else the document's URL. It dispatches the event trusted and returns whether it was cancelled. A cancelled one
  is left out of the console and the error log. window.onerror's five-argument form and its `return true` already came
  from handler_listener (js_dom.c), which until now had only been reached by worker errors re-fired at the window.
- Only plain uncaught errors and job errors fire. Unhandled promise rejections are HTML's unhandledrejection event,
  which is not modelled, and they keep only the log. The prelude's own failures have no window to fire at.
  JsPage.reporting (src/c/js_page.h:236) is the spec's guard against re-entry: an error thrown while the event is
  dispatching (a listener's own) is logged, not fired again.
- Workers already did this (workerscope.js reportException, #83); unchanged. self.reportError() on the window goes
  through the same path and now fires too, as HTML says.
- WPT: html/webappapis/scripting/processing-model-2 is not in the sparse checkout or in wpt_fast. In wpt_fast,
  /dom/events/event-global-is-still-set-when-reporting-exception-onerror.html still fails on "cannot read property
  'Function' of undefined" in its setup (another gap; not traced).

## #68 under Wine (2026-11-03): what ran, what did not, numbers

Wine is not Windows: this is evidence that the exe's Win32 calls do what the skin expects on one implementation of
them, not the owner's test on Windows. wine-10.0 (Debian 10.0~repack-6), a private Xvfb (:100, no window manager),
WINEPREFIX=~/.wine-browser. The exe: out/browser-dev.exe built from main 8ed9ea3 (scripts/build-windows.sh dev, zig
0.17.0) [logs/*-68-build-windows-dev.log], 3 618 304 bytes.
- Input: Wine ignores XSendEvent's synthetic key events (tests/linux_input.c typed nothing into the URL field); real
  device events through XTest work. tests/wine_input.c (new; libXtst.so.6 is installed, its header is not) lists the
  top-level windows and clicks, types, presses keys, scrolls and drags through XTest.
- Worked (screenshots in out/wine68, looked at): first paint and the chrome; typing an address and Enter; a page over
  plain HTTP from the fixtures server; HTTPS through WinHTTP (example.com, en.wikipedia.org, news.ycombinator.com);
  JavaScript (demo.html: timers, click handlers, DOM changes); a page text field (typed text shown, caret drawn);
  PNG, JPEG, GIF and BMP images in a page (the core decodes them); the console (F12, a line evaluated); Ctrl+T, the
  palette (">panel.split.right page"), two pages side by side and a seam dragged with the mouse (#106); Alt+F4 exits
  cleanly (session.bin, cookies.bin written under %LOCALAPPDATA%\Browser), and the next start restores the tabs.
- Numbers, Wine on this VM (not Windows, not measured on Windows) [logs/073056-68-wine-startup.log]: launch to the window viewable 1115 ms on the
  first run (Wine's own start), then 371, 382, 371, 383 ms; Alt+F4 to the process gone 19-135 ms. Resident memory
  with 3 tabs (example, demo, duckduckgo fixture) 74.9 MB, peak 80.6 MB (VmRSS/VmHWM of the exe's process).
- Seen, Wine only (fonts): the reload button's U+21BB, a CJK paragraph and U+FFFD draw as empty boxes. The fallback list
  (win32_text.c) names Windows fonts (Segoe UI Symbol, Microsoft YaHei...) that this Wine does not have; Windows has
  them. Not changed: a Windows skin naming Linux fonts for Wine's sake is the wrong fix.
- Seen, not Wine (the Linux skin shows the same): an image URL opened as the page shows its bytes as text (no image
  documents in the core); SVG in <img> is not decoded (HN's logo is an empty box); en.wikipedia.org's images and then
  its pages were refused by Wikimedia's robot policy ("Please respect our robot policy", seen on the Linux skin right
  after). Each is its own item if wanted.
- Disk: the prefix was 1.4 GB after wineboot (Debian's Wine copies every builtin DLL into system32 and syswow64); the
  1407 copies identical to /usr/lib/*/wine/*-windows/*.dll were replaced with symlinks: 1375 MB -> 136 MB, and the exe
  runs from it unchanged. ~/.wine-browser is kept (152 MB) for the next run.


## #107: panels, phase 4 of 4: Android

The brief: core-drawn panels on Android behind a config key, the native bottom bar staying the default until the owner
has tried the core one on the phone; PageView draws the core's chrome; the URL field gets the soft keyboard through an
InputConnection like page inputs; the default Android layout reproduces today's thumb-reach bottom bar and its swipes.

**The switch.** `global android.chrome native|core` (config.c, global only, default native). The core resolves it in
send_chrome into PlatformChrome.chrome_panels; jni_browser.c packs it as one more byte at the end of the chrome message
(Browser.Chrome.chromePanels, read only when present). MainActivity.showChrome flips modes when it differs:
setCoreChrome hides the native bar, strip, palette, status line, load bar and console views, tells PageView, and posts
the panel area; back to native posts a 0 x 0 area (panels_run then does nothing) and the views come back. Set it with
the palette: `>config.set global android.chrome core`, or about:config.

**The phone's layout is shipped config, its own text.** config_shipped_phone (config_shipped.c), picked by
BrowserConfig.phone_layout, which jni_browser.c always sets (it is the phone's skin; WPT on the JVM posts no area, so
nothing is laid out there). Same settings text as the desktop's (one macro), other layout lines, the same ids per piece
so a hand-written `panel 4 ...` is the toolbar in both:

    panel 1 layout 0 split-y 1
    panel 5 layout 1 page 0.6
    panel 6 layout 1 console 0.4,140px
    panel 3 layout 1 tabs 40px
    panel 4 layout 1 toolbar 48px

Why no column: nothing shares the page's width on a phone by default; a panel.split / panel.add makes one when needed
(tested: panel.add browser.tabs puts the view beside the page and the bar stays at the bottom; panel.reset gives the
page back).

**The tab strip takes room only while shown**, as the closed console already did. browser_post_panel_area's last
argument became flags: PANEL_AREA_CONSOLE (1: what every desktop skin's 0/1 meant, so no desktop caller changed) and
PANEL_AREA_NO_TABS (2). panels.c is_hidden reads both (the parameter is area_flags now; it was console_open). The phone
posts NO_TABS until the tab count button is pressed, so the default screen is today's: page, then the 48 px bar.

**The bar.** chrome.c build_phone_toolbar (ChromeFrame.phone): back (enabled while the tab has history either way, as
the native one), the URL field (the title at rest, the address while loading or edited, "Search or type a URL" when
empty), the tab count in a rounded box (CHROME_HIT_TABS_TOGGLE, new), the console button; 52 px buttons, the field the
rest; the load bar 3 px on its top edge. The palette hangs from the whole bar's width and opens upward (#105's rule
for a bottom toolbar). chrome_phone_layout is the shipped arithmetic for the skin's first frames, held equal to
panels.c's placement as floats at 9 sizes x 4 rooms (test_chrome phone_layout_is_the_phone_shipped_layout).

**What a touch means is decided in C** (chrome_phone.{h,c}, plain C, no JNI): PageView classifies the finger (down on
the page: the page's own GestureDetector as before, its events offset into the page rect; down elsewhere: a tap, a
long press after the system's timeout, a swipe past the touch slop, or drags in a panel) and calls chromeTouch; the
answer is one ChromeAction (post a command, an editor took the keyboard, post the area again, a panel input, a console
line, go to the background, the search engine menu) that MainActivity.applyChromeAction carries out. The native
BottomBar's rules, now in chrome_phone.c swipe(): from anywhere on the toolbar, 48 px of travel, more along than
across: up opens the URL field with the address selected, left the next tab, right the previous, no wrap; off while
the field is edited. Long press on back: forward. Long press on the field at rest: the search engine menu. Tap on back
with no history: moveTaskToBack, as goBack did. The system back key: leave the field if editing, else back or the
background (chrome_phone_back). Why in C: the host tests drive exactly what the phone runs (test_chrome 45 cases,
BrowserTest 15 over JNI), and the next skin with touch gets them for free.

**The keyboard.** chromeMirror is a second FieldMirror (1 px, transparent, under the page, as the page fields' one):
the IME talks to a real EditText, so composition, autocorrect, backspace, selection and the IME's own paste are the
platform's. Every change sends its whole state (text, selection, composing region; UTF-16 offsets turned into UTF-8
bytes in Java) to chrome_phone_mirror -> chrome_editor_mirror (offsets clamped to the text and onto a code point's first
byte). ChromeLineEditor gained selection_start/end and composition_start/end, which only the phone toolbar draws (the
selection tinted, the composing word underlined); desktop editors never set them. Which editor (URL field or console
input) and its selection come back through chromeEditor when an editor takes the keyboard; Enter is chromeEnter (the
URL field: chrome_url_enter as on the desktop; the console: the line out of a copy, the input emptied).

**State and threads.** One process-lifetime ChromePhone in jni_browser.c under a mutex (the core outlives Activities,
so does this): the core thread copies PlatformChrome, Platform.panels (rects and the panels' lists; Android now sets
Platform.panels) and the console text into it; the UI thread's natives build, hit-test and edit. The metrics are the
page's (copied once at create). PageView keeps the last chrome list, page rect and panel lists; refreshChrome rebuilds
them after a chrome message, a panels message, an action, a mirror edit or a size change, not per frame.

**PageView.** The page is drawn in its rect (clip + translate inside the scrolled canvas) and every page metric
(scroll range, layout width, height, revealCss, the viewport posted) is the rect's; the chrome's and the panels' lists
are drawn at density over the view in its own coordinates. The draw loop moved into drawList(canvas, list, scale,
top, height) unchanged; native mode calls it once with the view's numbers (snap reads drawScale instead of scale). The
vertical scrollbar is off in core mode (it would cross the bar). Videos' TextureViews are offset by the page rect.

**Not done, on purpose or for later.**
- Seams on the phone: the console's top edge is not draggable (a 6 px band nobody can aim at; a tap there is the
  page's). Resizing is panel.* commands or config.txt for now.
- Selecting text in the drawn URL field by dragging: the IME's cursor keys and its select-all work; a long press on the
  field opens the search engine menu as the native one did (that native field's own selection handles are gone).
- <select> keeps the platform dialog; the status line is the core's bubble on the page's bottom-left corner instead of
  the native yellow strip above the bar.
- Two live pages, as on the desktop (#106's limit).

**Found by the sanitizers, fixed:** ChromeAction.argument first pointed into the action's own number[] buffer (a tab id
as text). A copied action (the tests return it by value) then pointed into a dead stack frame: ASan's
stack-use-after-return in test_chrome [logs/055113-107-asan2.log]. An action is a value now; its argument points into
the ChromePhone (tab_text, console_line, the URL editor), valid until the next call.

**Measured.**
- Page load (what changed on that path: send_chrome resolves android.chrome once per chrome message; jni_browser.c's
  chrome callback copies the chrome into ChromePhone under a lock). ab-measure via tests/measure/load_bench.sh
  A_KIND=core BEFORE_REV=0615c2c (the phase 0 merge), 12 fixture sites, 15 rounds of A, B, A2, 5 loads per site per
  process, gcc -O2 (zig cc 22.1.8) both sides, the same JVM; host load ~2 on 2 vCPUs [logs/065327-107-load-ab.log,
  .verdict.txt]: first paint geomean B/A 0.996 [0.981, 1.015] against the A/A floor 0.997 [0.977, 1.014]; complete
  0.989 [0.977, 1.008] against 0.995 [0.976, 1.012]: **within noise**. One of 24 site rows crossed its floor
  (kagi-home first paint +2.7 %, floor +-2.6 %, its min ratio 0.964); rerun alone, within noise (+9.2 % median, min
  0.989, floor +-14.8 %) [logs/072328-107-load-ab-recheck.log, .verdict.txt]. No cost shown; none claimed.
- Phone paint: not measured (no device). PageView's native-mode draw is the same loop called once through drawList;
  core mode adds the chrome list (tens of items) and one clip per panel per frame. The chrome list is rebuilt only on
  chrome/panels messages, actions, IME edits and resizes, not per scroll frame.
- Speedometer [logs/065020-107-speedometer.log]: 20 "done true", 20 "no error" (fixture symlinked from main for the run,
  removed after; the "exit 1" is the script's final grep).
- Desktop chrome pixels (tests/chrome-screens.sh): not run. build_toolbar, the desktop layout arithmetic and the skins
  are not in the diff; ChromeLineEditor/ChromeView grew fields the desktop never sets. test_chrome's desktop cases and
  linux_smoke 30/0/0 are green.

## #112: the network requests view (tab.network, about:network)

What it shows, per request of the tab's page (one row each, oldest first; open a row for the rest): method and URL
(the final one after redirects, with the hop count), status or state (pending, receiving, failed, cancelled,
blocked (CORS)), type (document, frame, style, script, module, image, fetch, xhr, sync-xhr, eventsource, media,
worker, download), size received, duration and a 24-character waterfall (`.` waiting for the head, `=` receiving,
over the list's own time span); opened: url, final url, type and MIME, initiator, error, sizes, cache, timing
(queued, sent to first byte, receiving), request and response headers, and the body preview when kept.

**Where the data comes from.** The fetch layer, one hook per moment (browser_fetch.c): fetch_start makes the record
(net_begin), every hop handed to the platform records the headers actually sent (net_sent; a second hop counts a
redirect and moves the final URL), the head (net_head: status, headers, MIME, the wire size when an encoded answer
states its Content-Length), body pieces (net_body), the end (net_end: done, error, or cancelled when the owner had
let go: a slot found OWNER_NONE when its answer comes). Requests made by script reach the fetch layer through the
page's NetRequest queue: it now carries a kind (fetch, XHR, EventSource, media, worker) in the flags' bits 8-15 and
the initiator as a fifth packed field (js_web.c pack_net_requests, browser_tab.c poll_net).
- Initiator: the nearest script on the stack whose QuickJS name is a URL (JS_GetScriptOrModuleName walked up to 12
  levels; the prelude's own frames, net.js among them, have no URL name). Inline scripts are named
  "<page URL> inline script N". No line number: QuickJS names the script, not the line, and building an Error per
  request to read its stack was not worth it.
- CORS: the check is net.js's (the core fetches, script decides what the page may read). A refusal sends
  native.netNote(id), queued like a cancel; the record is marked "blocked (CORS)". A worker's refusal is not noted
  (its requests carry the page's ids, which the worker does not know; its netNote is a no-op).
- Not known to the core, and said so in the view instead of guessed: DNS, connect and TLS times (no platform
  reports them through platform.h); the size on the wire of an answer the platform decompressed without a
  Content-Length; HTTP caching (the core keeps none; a 304 is shown as "revalidated").

**Lifetimes and caps.** Records live in a per-tab ring (BrowserTab.net, netlog.c): NET_RECORDS = 512 records and
NET_TEXT_BYTES = 2 MB of strings (URLs, headers cut at 16 KB each), the oldest dropped first and counted
("dropped" in the view); freed when overwritten, on network.clear, when the tab's next document starts (a new page
is a new list) and when the tab closes. Bodies: kept only while a network view built rows for the tab in the last
3 s (a panel refreshes every 250 ms; an about:network page counts while it is being made) or the tab's
network.bodies switch is on (a tab config entry, gone with the tab); 64 KB per record, NET_BODY_BYTES = 4 MB per
tab in their own store, the oldest bodies freed first (their records stay).

**Credentials.** Cookie, Set-Cookie, Authorization and Proxy-Authorization values are rows of their own that show
"(hidden: open to show)" until opened (a panel's expansion; about:network's <details> is closed the same way), so a
screenshot shared for debugging shows that they were sent but not what they were. network.export writes them as
"(redacted)" unless asked `network.export unredacted`.

**Commands.** network.filter <words> (all must match: type:<prefix>, status:<code with x wildcards> or
status:failed|blocked|cancelled|pending|receiving, or text in the URL; empty: everything), network.clear,
network.export [unredacted] (HAR 1.2: the phases the core knows in timings, -1 for blocked/dns/connect/ssl; bodies
kept go in as base64; _resourceType, _initiator, _error), network.bodies (toggles the tab's switch). The HAR file
goes through the download path: the download folder, a free name, an about:downloads row; log.export goes through
the skin instead (Platform.command), which a HAR has no need of.

**Cost, measured** (recording is on for every tab, bodies off unless viewed): tests/measure/load_bench.sh with
A_KIND=core BEFORE_REV=1f8f1ea (the viz tree before #112) vs this tree, gcc -O2 both sides, 15 rounds A/B/A2, 12
fixture sites, 5 loads per site per process; host quiet (loadavg 0.9 at start, the other worker idle)
[logs/075235-112-load-ab.log + .verdict.txt]: first paint B/A geomean 1.009 [1.001, 1.019], floor A2/A 1.006 [1.000,
1.016]; complete 1.010 [1.001, 1.021], floor 1.006 [0.999, 1.015]: within noise (floor about +-1.6 %). Per request
the log costs a record in a preallocated ring, 4-6 small mallocs (method, URL, initiator, both header blocks, MIME)
and one header copy per hop; the 512-record ring is allocated at a tab's first request (512 x ~170 B).

**Seen and left.** The failed-request rows are drawn in the table's "gone" style (red, proportional font), so their
waterfall bars do not line up with the monospace ones of the other rows. A gone row with a value now shows the value
in the value column (table.c: before, any gone row spanned the whole width and its value was dropped in panels;
two other sources had such rows, the error log's and the timing errors', which now show their values too).
Screenshots: out/net-screens/{panel,panel-opened,panel-filtered,about-network}.png [logs/*-112-screens.log].

## #148: claude.ai's Turnstile, continued from #87/#117 (2026-11-03)

Rules kept (#76/#87/#117): standard APIs only, implemented truly; nothing aimed at the challenge's checks. Live loads of
https://claude.ai are listed one per line in out/c148/live-loads.txt; diagnostic builds (a QuickJS that logs failed
property reads, a js_worker.c that dumps worker sources and messages, preludes that log crypto.subtle calls, SVG text
calls, postMessage deliveries and the frame's DOM) live in out/c148/diagtree and are never in the tree.

**What the request sequence is** (HAR out/c148/honest-1.har): the 403 page, orchestrate, api.js, a flow POST, the
widget frame (~660 KB), the widget's own flow POST (~2 MB answer) and an eb POST, then a worker in the frame fetches
https://brunhild.challenges.cloudflare.com/.../i/... That GET is not a stream that stalls: it fails to connect.
brunhild has AAAA records only (no A record, checked against 1.1.1.1) and this VM has no IPv6 route; curl fails the
same way. The worker is a probe (a blob worker that evals what the frame posts, out/c148/diag2/worker-*.js): it posts
back the status and headers, or String(error). Ours posts the rejection as Fetch requires, so the probe completes
here as it would in Chrome on an IPv4-only network. The owner's network has no IPv6 either (curl -6 cannot resolve,
2026-11-03) and claude.ai passes there in a mainstream browser, so the widget tolerates this probe failing: it is an
observation, not the blocker.

**What the frame reads that we lacked, as observed:** crypto.subtle (it calls digest('SHA-256', ...) on 1 B to 34 KB
inputs), the SVG text content methods (getComputedTextLength on emoji and on 64-hex strings set in `font: italic 150px
serif` at 150 px, getExtentOfChar on an emoji: font fingerprinting), HTMLScriptElement.nonce, Node.baseURI,
navigator.plugins. Neither a real crypto.subtle (landed) nor a diagnostic SVG text shim (not landed) moved the widget
past "overrunBegin". nonce, baseURI and plugins/mimeTypes landed too (below); they were read by the challenge's
scripts (which realm, api.js's or the frame's, the failed-read log cannot say) and are not shown to move it either.

**Where it stops.** After the fingerprint stage the frame sends overrunBegin and then only heartbeats ("food" to the
parent, "meow" back, both delivered: out/c148/diag-pm), with the browser's CPU idle (out/c148/cpu-samples.txt: busy
~12-35 s, then about 5 % until the end). My reading of that: it is waiting for something, not computing. At food 54 (~80 s) api.js logs
"Turnstile Widget seem to have crashed" and the page reloads into a new challenge. The same with the Chrome UA (live 5),
so the UA is not the variable. What it waits for is not identified: no failed read, no unanswered request, no dropped
message was seen at that point. The frame's timers keep running to the reload (live 15: a
2 s tick and food until 80.8 s), so it is not a dead frame; "crashed" is api.js giving up on a widget with no result,
then reloading. Candidates not excluded (my list, none tested to the end): something the frame's VM checks and
silently refuses (it catches its own TypeErrors), an event we never fire, a value our engine answers differently
(SVG text metrics; performance.now() at 5 us). The next step that would decide it: instrument the widget's VM at the
point it stops scheduling work (the diagnostic QuickJS can record the last functions run before the idle period).

**crypto.subtle (landed).** src/c/webcrypto.c (SHA-1/256/384/512, HMAC, AES-GCM, P-256 ECDH in plain C, no system
library, so every skin runs the same code) and src/js/webcrypto.js (SubtleCrypto, CryptoKey, algorithm normalization,
key formats raw/jwk and spki for EC public keys; pkcs8, RSA, ECDSA, the other AES modes, PBKDF2 and HKDF answer
NotSupportedError). Page crypto became a Crypto with its operations on Crypto.prototype (WebIDL), as the worker's
already was. subtle is [SecureContext]: undefined on an insecure page, decided on each read. isSecureContext on a page
now counts loopback hosts and file: as potentially trustworthy (Secure Contexts), as the worker scope already did.
Checked against OpenSSL 3.5 (random inputs: 64 hash lengths, 64 HMAC key/message pairs, 60 AES-GCM key/IV/AAD/message
shapes, 25 P-256 public keys and ECDH secrets including scalars 1, 2 and n-1: 0 mismatches) and against published
vectors in test_web_globals. Sharp edges stated in webcrypto.c: the AES S-box lookup and the point-addition branches
are not constant time; GHASH is bit-serial. Promises settle from a task. Cost: the module loads on the first read of
crypto.subtle; nothing changes for a page that never reads it. Not measured.

**nonce, Node.baseURI, navigator.plugins/mimeTypes (landed, prelude.js).** plugins and mimeTypes are an empty
PluginArray and MimeTypeArray (HTML NavigatorPlugins without an inline PDF viewer; pdfViewerEnabled was already
false). baseURI is the first <base href> resolved against the document URL, else that URL (about:blank/srcdoc
inheritance not modelled). nonce is an internal slot set by the content attribute or the IDL setter (HTMLOrSVGElement),
put on the shared Element/HTMLElement prototype as this tree has one; no CSP, so never hidden on insertion.

**Found on the way, not fixed here (not shown to matter to the widget):**
- Images in iframes never fire load or error (a data: or http Image in a frame; the top page's fire). And a frame that
  starts an http image loses its timers: its setTimeout(…, 1500) never ran in 12 s while a sibling frame's did
  (out/c148/www/t4.html, inner4.html: a fixture for the item that fixes it).
- linux_http.c connects in getaddrinfo's order with no Happy Eyeballs (RFC 8305): on a host whose IPv6 is configured
  but unrouted, each new connection waits ~5 s for the v6 attempt to fail (claude.ai's document took 5.7 s here).
- A failed fetch's TypeError says why ("Failed to fetch: ConnectException: ..."); Chrome says "Failed to fetch". The
  reason distinguishes refused, unreachable and CORS-blocked hosts to script, which is the cross-origin probing a
  uniform network error prevents. Tried as a diagnostic (live 12): not what the widget waits on.
- performance.now() resolution is 5 us in pages and workers; HR Time coarsens to 100 us unless cross-origin isolated.

**The SVG text question (for the owner).** The widget measures text with getComputedTextLength and getExtentOfChar.
Ours: getComputedTextLength returns 0 for every element (prelude.js, an existing placeholder) and there is no
SVGTextContentElement at all. A true answer is a glyph advance and a glyph cell in the element's user space, which
needs SVG text layout: the text element's computed font (CSS font shorthand, !important), x/y/dx/dy and text-anchor,
and grapheme clusters measured as the font shapes them (the widget's emoji include ZWJ sequences that shape to one
glyph; our measure sums the parts: 396 px for one family emoji at 150 px, where a shaping engine with an emoji
font answers one glyph's advance; that expectation is mine, not measured in Chrome here). Neither the layout nor the painter
draws SVG text today. Options: (a) implement SVG text layout and painting for the simple case (one text node per
<text>, no textPath, no rotate) with these methods reading the laid-out glyphs; (b) keep the methods absent and
remove the 0-returning placeholder, so feature checks fail cleanly. (a) is a real feature with a visible benefit
(charts' labels); (b) is a small honest change. Either is the owner's call; neither is shown to unblock Turnstile.

### #150 page-load cost of #148's per-page objects (Crypto, plugin arrays)

Merged with the cost accepted as unmeasurable at this floor: load_bench A/B cdd1996 vs ec3d3c8, n = 15 rounds, no row
slower beyond its A/A floor, 17/24 rows within noise (floors ±4.6-19.7 %), 7 rows with floors over 20 % (host under load
from another lane, loadavg 1.05-1.97). Min ratios lean slightly slower (>= 1.0 on 19/24 rows), so a quiet-machine rerun
is the way to find a 1-3 % cost if one exists. Log: logs/185115-150-load-ab.log and .verdict.txt.

## #149: name lookup and connection racing in the Linux skin (RFC 8305)

**What was slow.** #148 saw ~5.7 s on every new connection and blamed IPv6 connects. Measured here
[logs/170421-149-dns-probe.log]: IPv6 connects fail in 0 ms (ENETUNREACH, no v6 route) and getaddrinfo already
puts IPv4 first. The time is getaddrinfo(AF_UNSPEC) itself: the first one on a thread takes 5.13 s, the next on the
same thread 0.13 s. glibc sends A and AAAA in parallel from one socket, one answer is lost on this network, it waits
its 5 s timeout and then switches that thread's resolver to one query at a time. Every HTTP exchange here is a new
thread, so every new connection paid it. One lookup per family: 60-65 ms on a fresh thread.

**Decision.** linux_http.c's connection_open does RFC 8305: AAAA and A on two detached lookup threads, connecting
starts on AAAA at once or 50 ms after A (Resolution Delay), attempts alternate families from IPv6, 250 ms apart
(Connection Attempt Delay) or at once after a failure, first connect wins, losers closed, TLS on the winner only.
One deadline (the request's timeout) now covers lookup plus race; before, each address had its own. A cancel is now
seen during the lookup (the lookup thread itself runs on until getaddrinfo returns, then frees its share).

**Measured.** TTFB through the harness tests/measure/ttfb_bench.c (fresh thread per sample), 12 rounds A/B/A2,
load ~1.1 [logs/171227-149-ttfb-ab.log]: example.com 5678 -> 618 ms (floor -0.3..+0.1 %), claude.ai 5680 -> 608 ms
(floor -0.5..+0.3 %): faster by 89 %. Cost on loopback, 15 rounds, median of 40 setups per process
[logs/171746-149-loopback-ab.log]: a name ("localhost") 1161 -> 1369 us, slower by 18 % (floor +-7 %), +~0.2 ms per
new connection for two thread creations and two getaddrinfo calls; an IP literal 837 -> 894 us (+7 %, at the floor's
edge). Accepted: a new connection to a real host costs a DNS round trip plus a TCP and TLS handshake (600 ms here),
and keep-alive reuse skips all of it. Not measured: a full page load through the Linux skin (the fixture page-load
benches never reach linux_http.c), and the phone.

**Other skins.** Windows: WinHTTP connects for us; the session asks for WINHTTP_OPTION_IPV6_FAST_FALLBACK (140),
unverified on Windows. Android: HttpURLConnection (Browser.java:948) is left as it is.
## #151: frames' images and messages, and what Turnstile's widget waits for (2026-11-03)

**A frame's message to its parent could sit forever.** window.postMessage is a 0 ms task in the receiving
window (prelude.js: intrinsics.setTimeout in the target realm). js_seam.c ran the timers of a page, then of each
frame, and took each page's next due time from its own turn. A frame's timer that posted to its parent added a
timer to a page whose turn had passed, so the tab's due time missed it and nothing woke the tab until some other
event did. #148 saw this as "a frame that starts an http image loses its timers"; it is any frame's timer posting
to an earlier page in the walk (the last frame of two image-free frames shows it, out/c148/www/t6.html). Now the
whole tree runs first and the soonest due time is read from the whole tree afterwards (page_next_timer), after the
media run too.

**Images in frames.** Only the top document's images were ever collected and fetched (tab_pump_images reads
tab->page->document), so an <img> or new Image() in a frame never fired load or error. Frames' images are now
fetched (OWNER_FRAME_IMAGE) and decoded on the decode worker; the answer is matched by the frame page's realm id
(a frame navigated since has another realm) and the image's generation (a src changed since). They are not painted
(layout.c leaves IMAGE items out of a frame's display list: the skin's bitmaps are keyed by the top document's image
table), so every frame image is requested whatever its box and its pixels are dropped once installed; only its
natural size and its events remain. A frame's `dirty` gates the collection (the walk over its tree runs after every
script), and is taken by that pass rather than by the shell. Sharp edges: no per-frame parallelism cap (frames hold
few images), and a frame's <base href> is not used to resolve them (the frame's URL is). Cost: the fixture page-load
A/B against 114e69d is within noise (first paint 1.014 [0.996, 1.060], complete 1.005 [0.987, 1.058], floor about
+-5 %, 15 rounds, 12 sites, host quiet, logs/194000-151-load-ab2.log); phone not measured.

**What the Turnstile widget waits for (claude.ai).** Measured with a diagnostic QuickJS (out/c151/tracetree): after
the widget's flow POST answers, its challenge VM runs one synchronous stretch of about 11.6 s on the core thread
(about 11 million JS calls). The widget's watchdog compares Date.now() with the start against
_cf_chl_opt._6f9692910c24ac74e2145f18 = 10000 ms; it cannot run during the stretch, runs right after it, and posts
overrunBegin ("Why is this verification taking longer?"). api.js then allows 50 watchcat ticks of 900 ms (45 s) for
overrunEnd or a result before it logs "crashed" and reloads. So in the loads that fail, the widget is not waiting on
an event we never fire; it overran its own 10 s execution budget in our interpreter, then idled with no request,
message or event pending that the trace could see. After (1) and (2) landed, two of three plain loads passed the
challenge (live 5, live 6): new requests to .../h/g/ci/ and .../h/g/pat/ (a Private Access Token probe, 401 as in a
browser without it) and the parent's result POST, then claude.ai/ 302 -> /login. Which of the two fixes made the
difference is not established: no A/B of loads was run (each is a live challenge), and Cloudflare's decision may
vary per load.

**Next blockers seen (not fixed).** Live 6: /login answered 403 with a second challenge although cf_clearance was
stored for claude.ai (out/c151/live6-plain/browser/cookies.bin). Live 5 reached /login (200) but its
assets-proxy.anthropic.com sheets and scripts failed "connection closed during the handshake"; that load had gdb
attaching to the browser about once a second (stack sampling), which stalls every thread for ~1 s, so a server
dropping a stalled handshake is the likely cause (my reading; the same URL loads fine alone). The engine speed is the
root of the overrun: a faster interpreter path for this VM, or running it off the core thread (it is a frame's
script; nothing requires it to block the top page), would both shorten the stall that trips the 10 s budget.
Neither is a small change.

**Seen, not changed.** img.width reflects the content attribute (js_dom.c reflected table) and answers 0 for an
unsized image; HTML's getter answers the rendered width, else the natural width.

## #154: the Turnstile widget's long run, measured; cf_clearance; atob in C (2026-11-03)

**The stretch is not a diagnostic-build artifact.** On the plain -O2 dev build (no debugger, no diagnostic engine;
per-thread CPU read from /proc every 50 ms, which does not stop the process the way gdb does), from the widget's fo
answer to the core thread going idle: 15.15 s, 8.70 s and 10.45 s wall (core CPU 14.46, 7.86, 9.96 s) in three live
loads, host load 1.1-1.75 from another worker. overrunBegin fired in all three. The work differs per challenge, so
one live load says little about a speed change; the profile share is the steadier number.

**cf_clearance is fine.** It arrives on the parent's POST .../challenge-platform/h/g/fo/... answer as
`HttpOnly; SameSite=None; Partitioned; Secure; Path=/; Domain=claude.ai; Expires=+1 y`; the jar stores it and sends
it on GET /login (unredacted HAR every 2 s, out/c154/c1-load2). cookie.c ignores Partitioned (no partition keys at
all); that is harmless here because the cookie is set and read in claude.ai's own top-level context. A /login 403 with
cf_clearance attached is Cloudflare's decision, not a missing cookie. Two of three plain loads reached claude.ai's own
sign-in page, each only after overrun, the widget "crash" and ~78 s.

**Where the time goes** (sampler: LD_PRELOAD, a CLOCK_THREAD_CPUTIME_ID timer per thread, PC + frame-pointer chain;
JS frames from a diagnostic copy of quickjs.c that exports its current stack frames, out/c154/jsprof, never in the
tree). Before the fix: the widget's own code 80 %, our prelude.js 17 % (all of it atob), stylesheets.js 1.7 %; by C
self time quickjs.c 92 %, our src/c 0.3 %, GC cycle collector 0.6 %. After the fix the widget is 96 % of the run:
interpreter self 52 %, interpreter helpers 41 % (JS_FreeValueRT 8, JS_ValueToAtom 7, JS_NewArray 3, JS_GetProperty
2.3, allocation ~6), builtins 6 %. No other page shares the thread in a way that matters (orchestrate page 0.4 %).

**atob moved to C** (js_web.c js_native_atob, windows and workers). The script atob did BASE64.indexOf and a string
concatenation per character, and the widget decodes its challenge program with it. atob A/B on 256 KB: faster by 98 %
(new/base 0.0195, A/A floor [-0.6 %, +1.5 %], 15 rounds, tests/measure/atob_ab.sh, logs/205624-154-atob-ab.log);
prelude.js's share of the widget run 17.2 % -> 1.0 %. Page-load A/B within noise (B/A first paint 1.022 [0.991,
1.063] vs floor 1.004 [0.978, 1.044], logs/*-154-load-ab.log; B was the slower side on 10 of 12 sites, unexplained,
not re-run on a quiet host). Speedometer 20/20.

**What is left is the engine, and only the engine helps.** The overrun is the widget comparing Date.now() against its
own 10 s budget, inside its own frame: running the frame off the core thread would keep the top page responsive but
would not shorten the widget's run, so it does not fix the overrun. The run needs roughly 1.2-1.6x faster
interpretation to stay under 10 s across the challenges seen (8-15 s). Measured options: QuickJS -O3 instead of -O2,
micro.js rows close to the widget's profile, 9 rounds: geomean B/A 1.011 (A/A 1.002, range 0.980-1.025): no gain
(logs/*-154-quickjs-O3-ab.log, out/c154/flags_ab.sh). PGO was refuted on this host in milestone 12 (above). Computed
goto dispatch is already on (DIRECT_DISPATCH). What remains are engine designs, not flags: a cache for computed
string keys (JS_ValueToAtom 7 %: each obj[string] hashes the string into an atom), cheaper refcount release and small
allocations (~14 %), and the dispatch itself (~14 % of samples land on dispatch lines). Each needs a design written
before vendor/quickjs-ng is touched.

**Seen, not changed.** CSSStyleSheet.cssRules builds a new array of new rule objects on every read (stylesheets.js
ruleObject, 1.5-1.9 % of the widget run); CSSOM says [SameObject] CSSRuleList.

## #155: myanimelist.net's front page (owner's Windows screenshot, 2026-11-03; branch mal)

Evidence: reports/myanimelist/2026-11-03-owner-windows.png. Reproduced on the Linux dev build at the owner's width
(1920x1010, own Xvfb and profile under out/). Six causes, each with a red test first:

- **Carousel captions past the carousel** (owner's 1). `span.title` is absolute inside a relative `a.link`, inside
  `li`, `ul`, `.widget-slide-outer` and `.widget-slide-block`, all `overflow:hidden`. layout_deferred applied only the
  containing block's own clip. CSS 2.1 11.1.1: overflow clips every descendant whose containing block is inside the
  clipping box. PositionedBox.outer_clip keeps the ClipRecord open where the containing block was laid out; the
  deferred box pushes one rect, the intersection of its block's clip and that chain (layout.c layout_deferred). The
  flow's clip pushes are final by then (heights written when their blocks ended). Hit tests are unchanged (they never
  had clip records). A clip ancestor inside the containing block still does not clip (test ..._escapes_...).
- **Covers missing / reloading forever** (owner's 2, Linux and Windows). lazysizes keeps
  `getElementsByClassName('lazyload')` for the page's life and unveils whatever is still in it. Ours was a snapshot,
  so loaded images stayed in it: every check set their src again (971 GETs each for the first three covers in two
  minutes), and lazysizes' in-flight count stayed near its cap of 8, so the sidebar's images were never unveiled. The
  two getElementsBy* now return the querySelectorAll array behind a Proxy that refills it in place on any read after
  native.treeGeneration (Document.layout_generation) moved. document_append_child bumps it too (the parser's path),
  which makes selector.c's existing claim "moves on every attribute or tree change" true.
- **Covers broken on Windows** (owner's 2). myanimelist picks .webp URLs when the document request's Accept names
  image/webp (curl: 64 .webp URLs with it, 0 without). The Windows skin has no decode_image. Accept (documents and
  images) names image/avif and image/webp only when platform.decode_image is set. Windows now gets JPEGs; a WIC WebP
  decoder is still not there (#68 note).
- **Dark band down the left** (owner's 4). Quantcast's consent overlay is `position:fixed; z-index:99999999999999`.
  style.c cast the float straight to int32_t: undefined, INT32_MIN on x86, so the overlay painted under the whole
  page and showed only beside it. Clamped now (CSS Values 4). The consent dialog shows on top, as in browsers.
- **Small black box top left** (owner's 4). The left ad rail (`right:1065px`, absolute) holds a `width:300px!important`
  wrapper (min-width 1670 px query) with a right-aligned 160 px image. In a shrink-to-fit measure a nested block's
  extent was where its content ended, so the rail measured 160 while the wrapper laid out at 300 and the image sat
  140 px right of its place, under the page; 20 px of it showed. A block with a definite width now counts at that
  width in a measure (layout.c layout_block, measures_frame).
- **A grey band across the page at the first viewport's bottom** (seen on the way; the owner's "top strip" is most
  likely this or plain scrolling, not confirmed). jQuery 3's buildFragment empties its fragment with
  `fragment.textContent = ''`; document_set_text_content ignored non-elements, so the stale wrapper stayed first and
  `$('<div id="fancybox-wrap"></div>')` came back as a bare div. The fancybox wrapper lost `display:none` and its
  20 px shadow images drew at viewport height. Fragments (and shadow roots) now have their children replaced.
- **Not bugs** (owner's 3). Each episode card's `.title` holds two `a.di-b` (display:block) links, the two latest
  episodes, so two lines is MAL's design. The arrows are 30 px windows on a 60 px circle sprite
  (`background-position:-30px 0` for the left one): half circles by design.
- **Seen, not fixed**: `text-indent` is not implemented at all (no field in style.c/layout.c), so image-replacement
  text shows (`.btn-play{text-indent:-9999px}` draws "play" over the trailer cards). getBoundingClientRect of a fixed
  box reports a scrolled top; getComputedStyle(...).zIndex is "". Out of scope per the brief: cmp.inmobi.com console
  errors, reCAPTCHA's DataCloneError.
- **Relative top/bottom percentages** (found by wpt_fast after the measure fix): they resolved against the width;
  now of the containing block's height, auto when that is not definite (position-relative-010 passes on its merits).
- **Cost**: layout A/B, clang -O2, base 6c40c38 vs 9307cf4, 15 rounds x 21 first frames, A/B/A2, host load 1.9
  [logs/220058-155-layout-ab-verdict.log]: total within noise on hackernews (-0.4 %, floor +-3.7 %), wikipedia
  (-0.0 %, +-4.3 %), kagi (+0.3 %, +-2.1 %). The live collections cost one native call per read and a query only after
  a change; not benched separately (Speedometer 20/20 with them). Phone: not measured. Kept.

## #161: myanimelist anime page, Taboola's "out of memory" and "Uncaught null" (owner's Windows build, 2026-11-04)

Evidence: reports/myanimelist/2026-11-04-owner-windows-taboola-oom.png. Every error at
cdn.taboola.com/libtrc/myanimelist/loader.js:52:404655, one `<anonymous>` frame each.

- **Where the errors land is not what fills the heap.** In today's loader (52 lines, "//ab -> 32") 52:404655 is inside
  `function ut(){const e=PB();setTimeout(()=>{ct.push(PB()-e)},0)}`, which `setInterval(ut, 1e3)` runs for Taboola's
  event-loop-lag measure. One small push per second. Once the heap is at the cap, the push that has to grow `ct` fails
  every second, so it is the line the console shows. The growth itself was not seen here.
- **"Uncaught null" is the same OOM.** vendor/quickjs-ng/quickjs.c:8481-8484: when the InternalError object can't be
  allocated either, QuickJS throws JS_NULL ("out of memory: throw JS_NULL to avoid recursing"). No page script throws
  null, and other engines would show their own OOM, not this. In the screenshot one null comes per ~10-11 OOM lines.
  That fits Taboola's 10 s perf timer (gt, measureInterval 1e4) failing on a smaller allocation next to the 1 s one.
  This is an inference from the rhythm and was not measured.
- **Not reproduced.** Heap measured with a temporary probe: js_tab_heap every 5 s into the trace, the malloc_size the
  320 MB cap checks. Runs on the Linux dev build, consent accepted so the loader loads:
  - Plain: 63-69 MB, flat.
  - Taboola's perf sampling forced on (`?taboola-force-perf=true`; it is otherwise on for `traffic:50` = half the
    loads), scrolled to the bottom: 64.17 -> 64.18 MB over 11 min. Object count was constant; fast-array elements
    rose 60 a minute, which is `ct`.
  - Windows exe under Wine: 63.8 -> 64.0 MB over 6 min. Page timers looked stopped under Wine, so this run is weak
    evidence.
  0 "out of memory" in every run. Which of (a)-(d) it is stays open: nothing here grew.
- **Fixed on the way: performance.setResourceTimingBufferSize / clearResourceTimings were missing.** Taboola calls
  `pf.sb(...)` unguarded, both on its widget request path (TrcCall) and in its perf module's WK() before its first
  mark. Here that threw "Error in sendTaskToFader", and the widget request (trc.taboola.com/myanimelist/trc/3/json)
  was never sent: a path no other browser takes. Both are no-ops now, because the timeline records no resource
  entries. With them, the widget is requested and rendered (11130 chars). The heap was 77.4 MB at 30 s, then held at
  71.85-71.86 MB from 1.5 to 8 min with perf forced on, 0 OOM. The owner's build took the throwing path, so this is
  not the fix for the runaway. It only takes away one difference from Chrome.
- **What would find the runaway:** the heap's make-up at the moment the cap is hit on the owner's machine. Two ways
  to get it: about:memory's "JS heap (tab N)" rows when it happens, plus how long the tab was open and what was done
  in it; or a one-time error-log line with js_tab_heap's breakdown the first time a page hits the cap, so log.export
  carries it. The second is not built; it waits for the owner's call.
- **Owner chose (b), built (2026-11-04, worker w-67bff9, e493768): one js-heap error-log entry per page load at the
  first JS out-of-memory** (src/c/js_seam.c js_report_exception; kind `js-heap`, src/c/error_log.h). The entry's URL is
  the top page; its source is the throw's file:line:column when there is one; its message holds JS_ComputeMemoryUsage's
  rows (malloc bytes and blocks, limit, our allocator's peak, objects, properties, strings, arrays, shapes, atoms,
  functions with bytecode, binary objects), the exception's first line and the frame URL. Only the first one per load:
  the top page holds the flag, because frames share its runtime and its cap.
  - Measured in the red test: an allocation loop in a frame timer, with the cap forced to the heap's current size plus
    2 MB, got `null` and not "InternalError: out of memory" both times. QuickJS throws null when it cannot allocate the
    InternalError either (quickjs.c JS_ThrowError2), so null is the usual shape at the cap, the owner's "Uncaught null"
    included. A page can also `throw null` itself, so null counts only when the heap's high-water mark
    (JsHeapCount.peak_bytes) came within 1/16 of the limit. The test checks that a `throw null` far below the cap
    writes no entry.
  - Sharp edge, measured in the same test: QuickJS frees by refcount while the stack unwinds, so the rows show what is
    still held when the exception reaches js_report_exception. The test's entry read heap 1720848 B against a limit
    of 3044128 B, with peak 3168448 B: the loop's array had already been freed. Taboola's growth, if it is in its
    lag-sample array or anything else that stays held, shows in the rows. A transient spike shows only in the peak.
  - Cost: the usage walk visits every object, so it runs only for an exception that is null or reads exactly
    "InternalError: out of memory", and only until the load's entry is written. Other uncaught errors pay one
    memcmp and one tag test. Not benchmarked: the walk runs at most once per load except for a page that throws null
    below the cap, and that page pays one walk per such throw.

## #162: the console reads logged objects only when someone looks (owner: "lazy", 2026-11-04)

Evidence: reports/2026-11-04-owner-windows-claude-console.png (Turnstile's `{} (x18)`, `NaN (x2)`, hex names). #117
left how eagerly the console reads logged objects to the owner; the owner chose lazy.

- **What changed.** console.log/info/warn/error/debug (and the prelude's aliases) are C's js_seam.c console_log. A
  call with an object among its arguments is recorded, not read: JsConsoleEntry (js_page.h) holds the realm page,
  one reference per argument, the text offset where its line goes, and console.error's wall/monotonic time. No
  getter, toString, valueOf, property walk or %o expansion runs inside the call. A call with only primitives is
  formatted at once: nothing of the page runs to format a string or a number.
- **When it is read.** Once, by js_tab_console_format, when someone looks: browser.c send_console while the console
  text is wanted (the panel open, or the Linux skin's --console-file); browser_commands.c run_log_export (Android's
  export runs after it); sources.c source_log (about:log, the log panel); the `errors` console command. Under the
  script budget; only the entries waiting at the start (a getter that logs is formatted next time, not in a loop).
  With the console open the read happens after the task, in send_console, not inside the page's call either.
- **Where the line goes.** At the call's place in the stream: entries are in call order with their offsets, the
  text before the oldest entry is what the tab may take (js_tab_console), and a settled entry is spliced in at its
  offset. The console reads in call order whatever was formatted when.
- **Bounds and the unread form.** 1000 waiting entries per tab (CONSOLE_PENDING_LIMIT; Chrome's message storage
  keeps 1000 too, recalled and not checked against its source), 64 arguments per call (the rest counted:
  "[N more arguments not kept]"), and a waiting entry holds back at most 256 KB of later console text. Memory: the
  ring is 1000 x 56 B = 56 KB, allocated on the first logged object; arguments 16 B each, at most ~1 MB in all; plus
  whatever the held objects keep alive in the page's heap (bounded by the page's 320 MB JS heap cap, not by this).
  Past a bound, on console.clear()/the clear command, and when the frame or page that logged it ends
  (frame_destroy, page_destroy), an entry is written without reading any object: primitives as usual, objects as
  `[unread object]` / `[unread array]` / `[unread function]` / `[unread error]` (engine class checks only, no
  property read, no Proxy trap). clear drops the waiting entries with no text at all.
- **The Formatter moved into C** (console_format; #113's rules): %s String(), %d/%i/%f the numeric prefix of
  String(current) turned into a number by the engine's own string-to-number (no page parseInt, no strtod locale),
  %o/%O the console's display form, %c consumed, a specifier with nothing left stays as written. One difference
  from #113: %o of an Error shows the error (name: message and stack) where JSON.stringify printed `{}` — the
  owner's `{} (x18)` was that.
- **The error log.** console.error's entry is written when its line is formatted, with the call's time
  (error_log_add_at): its line can sit after newer ones in the ring while its timestamp says when the page logged
  it.
- **Measured.** Microbench (tests/measure/console_ab.sh, clang -O2, cc49d4f vs 37526ae, 15 rounds A/B/A2, console
  closed, 10 000 calls per run) [logs/020301-162-console-ab-verdict.log]: `console.log({a,b,c})` faster by 41.2 %
  (60.1 -> 35.3 ms, A/A floor [-1.3 %, +2.8 %]); the widget's `console.log('%c%o', css, error)` faster by 74.2 %
  (118.9 -> 30.7 ms, floor [-0.6 %, +4.6 %]). The new side includes settling 9 000 entries unread past the bound.
  Live claude.ai, 3 loads per side alternating, console closed, host load 3.8-5.6 from another lane
  (reports/c162/widget-runs.txt): the widget's first run took core CPU 7.3/17.4/10.7 s before and 10.7/12.9/7.5 s
  after; no difference visible at n=3 with a different challenge per load (#154's profile already put the run in
  the widget's own interpretation, not the console). Sign-in page reached: before 0 of 3, after 2 of 3 — not
  attributable to this change at that n (#154's build reached it 2 of 3 too). Phone: not measured.
  Page-load A/B (load_bench.sh, 15 rounds x 12 sites, gcc -O2, host loaded) [logs/022010-162-load-ab.verdict.txt]:
  first paint B/A 0.999 [0.926, 1.037] vs floor 0.959 [0.867, 1.027]: within noise. Kept.
- **Left.** Workers' console (js_worker.c worker_console) still formats at the call on the worker thread: a lazy
  one needs the core to ask the worker thread to format (a cross-thread design). The call's source location is not
  recorded: nothing shows one today and QuickJS has no cheap line lookup. Promise jobs a getter queues while being
  formatted run with the next task. hcaptcha's `Uncaught TypeError: not a function at domError (net.js:25:53)` seen on
  claude.ai's sign-in page: not looked at.

## #167: sahibinden.com / claude.ai Turnstile errors on Windows 1a1266cbb219 (2026-11-04)

Evidence: reports/sahibinden/2026-11-04-owner-windows-errorlog.txt (sahibinden, 5 loads, 403 challenge each, widget
console.error 5-7 s after load) and reports/sahibinden/2026-11-04-owner-windows-claude-network.txt (claude.ai, same
sitekey 0x4AAAAAAADnPIDROrmt1Wwj, error at +6 s after: ci image 4154 ms, brunhild failed (IPv6 probe), pat 401 1 B,
eb POST chl_api_m 200 2 B). Both logs show the lost text: `[unread error]` / `[unread object]` (about:blank and the
challenge frame, settled unread at frame/page teardown, js_seam.c console_settle_page -> console_put_unread) and
`<unprintable>` / `{}` (read path, js_seam.c console_put_value / js_display_string). Coordinator's guess (not
established): the early error is Windows-only (Win32 skin or Wine); on Linux #148/#151/#154 saw an 8-15 s run.

**What the widget logs (observed, Linux, base build e5f901d, 2 live sahibinden.com loads, 12:18 and 12:21).** A
diagnostic build (never committed: a stderr dump of each console argument's class, own property kinds and prototype
chain, no page code run) recorded every console call [reports/sahibinden/2026-11-04-linux-diag-console-calls.txt].
Per widget load there are exactly 4 console.error calls, 2 in the widget frame and 2 in an about:blank frame it makes,
the same count and URLs as the owner's Windows log:
- `console.error('%c%d', 'font-size:0;color:transparent', e)`: e an Error whose own name, message and stack are
  getters (class Error, `names(3): name:a message:a stack:a`).
- `console.error('%c%o', 'font-size:0;color:transparent', o)`: o a plain object with no own properties whose
  prototype is a Proxy.
Around them ~50 console.log calls of the same family: a RegExp and a function with own toString, an element with an
own `id` getter, an Error with an own stack getter, `''` strings. Every one is shaped so that formatting it runs a
getter, a toString or a Proxy trap: a devtools-open probe. None is an error the widget hit. The owner's `{}` is %o
of the Proxy-prototype object (it has no own properties: `{}` is its honest JSON); `<unprintable>` is %d of the probe
Error when someone looked (String() runs its getters and threw); `[unread error]`/`[unread object]` are the same two
calls settled at frame teardown. So the coordinator's reading "a JS failure at 5-7 s, not slowness" is not supported:
the 5-7 s is when the widget runs its probe battery (on claude.ai right after the eb chl_api_m POST), on Linux too.

**(A) the fix: an error keeps its text without page code** (js_seam.c console_put_error_without_page_code,
error_field_without_page_code). name and message come from data properties (own or inherited along non-Proxy
prototypes), the stack from the engine's slot through Error.prototype.stack's getter, recognised by identity with
the one taken at context creation before any script (JsPage.error_stack_getter, js_page.h; released in
frame_destroy). A field that is the page's getter is named, not run: the probe reads `Error [getters: name, message,
stack]`. Used when (1) a frame or page ends with entries waiting (console_settle_page, every entry), (2) a
console.error is settled unread (bound, held text: console_entry_text upgrades CONSOLE_UNREAD to
CONSOLE_UNREAD_SAFE for is_error), (3) someone looks and String() of an error throws (js_display_string,
console_put_converted). (3) also replaces JS_ToCStringLen with JS_ToString for errors: QuickJS's
js_force_tostring quietly answers `.message` alone when String() throws ("kept" for TypeError('kept')). Non-error
objects unread stay `[unread object]` etc.; a console.log (not error) entry pushed out of the bound stays unread
(the #162 bench path). Sharp edge: an error logged through another realm's console (top.console.error(frameError))
compares against the wrong realm's getter and reads `[getters: stack]`.
Tests (red before, green after): tests/test_error_log.c test_console_error_keeps_text (9 checks red
[logs/122603-167-red-error_log.log], 30/0 green [logs/123012-167-green-error_log.log]); tests/test_browser.c
console_error_export_after_frame_gone_keeps_text (red: `| [unread error]` [logs/123208-167-red-browser.log]).
- **Measured (A)'s cost.** tests/measure/console_ab.sh, clang -O2, 15 rounds A/B/A2, 10 000 calls, console closed;
  console_bench.c gained an `errorlog` workload (console.error('%c%o', css, error): 9 000 of them settle past the
  bound and now read the error's data). vs main e5f901d [logs/130900-167-console-ab-vs-main-verdict.log]: objects
  within noise (1.0013, floor [-0.5 %, +1.3 %]), widget within noise (1.0026, floor [-0.3 %, +1.7 %]), errorlog
  slower by 16.0 % (30.6 -> 35.5 ms, about 0.5 us per settled console.error, floor [+0.1 %, +1.7 %]). Accepted: it is
  the price of a log entry that says what was logged, and only console.error pays it. vs pre-#162 cc49d4f
  [logs/133300-167-console-ab-vs-cc49d4f-verdict.log]: objects faster by 41.3 % (59.5 -> 34.9 ms, floor [-1.3 %,
  +3.4 %]), widget faster by 73.7 % (115.0 -> 30.2 ms, floor [-1.4 %, +0.6 %]), errorlog faster by 69.9 % (117.5 ->
  35.4 ms, floor [-1.1 %, +0.4 %]): #162's speedup is kept. (A run against 37526ae, #162's own first commit and not
  its base, is in logs/131900-167-console-ab-vs-37526ae*.log; console_ab.sh now applies its pre-#162 shim only to a
  base that lacks js_tab_console_format.)

**(B) on Linux with (A) in place (fixed build, one live load each, 2026-11-04 10:17 and 10:20 UTC).**
sahibinden.com [reports/sahibinden/2026-11-04-linux-c167-errorlog.txt, -console.txt]: 403 at +0.6 s; the first
widget (2uidj) logged nothing at all and api.js printed "Turnstile Widget seem to have crashed" at +60 s, reload; the
second (c9sls) ran the probe battery 9.9 s after its 403 and crashed the same way; the third started. claude.ai
[reports/sahibinden/2026-11-04-linux-c167-claude-errorlog.txt]: 403 at 10:20:31, the 4 probe console.errors at
10:20:39.65 (+8.6 s; the owner's Windows: +6 s), crashed at +62 s, reload into /login 403. The error log now reads
`Error [getters: name, message, stack]` / `{}` / `[unread object]`: the probe objects as they are.
The owner's Windows log has the same shape: probes 5-7 s after some loads (09:06:52, 09:07:00, 09:10:21), none after
others (09:08:02, 09:09:08), and the next 403 65-75 s later (the crash-and-reload loop). So:
- The Windows behaviour reproduces on Linux; it is not Windows-only (the coordinator's guess). Wine not run: nothing
  differs to explain.
- No call fails. The console.errors are the widget's devtools probes, and no uncaught error, missing API or
  console.error other than the probes appears in the two exported error logs (kinds: http-status 2,
  js-console-error 4, each) or in the console text of the four Linux loads (0 "Uncaught" lines). "Which call it fails on" has no answer
  in the console: the widget gives up silently, as #148 found (overrunBegin, then heartbeats until api.js declares it
  crashed at ~60 s; #148 measured ~80 s).
- "It does not take 10 minutes": consistent: each widget is abandoned after ~60-75 s and the page reloads into a new
  challenge, forever.
- What is left is #148's open question, what the widget waits for after its fingerprint stage. The next step that
  would decide it is still #148's: instrument the widget's VM where it stops scheduling work (last functions run
  before the idle period, out/c148/diagtree's diagnostic QuickJS). Not done here.

## #169: where Turnstile's widget waits before api.js says "crashed" (2026-11-04, branch twait from errlog eb51d25)

Checkpoints as they land. Diagnostics only under out/c169 and out/turnstile-replay (never in the tree): the #165
replay harness (tests/measure/turnstile-replay, copied from qjs a422a3d) plus out/c169/diag_patch.py, a trace in a
copy of quickjs.c (BROWSER_DIAG_TRACE=file): E = a task entering page code, R = async resume, W = page code calling a
watched API (setTimeout, addEventListener, postMessage, fetch, then, ...), T/S = a pending promise getting a reaction
and settling, P = a posted message's JSON. Recording: ~/projects/browser-wt/qjs/out/qjs-proto/rec2 (read in place).

- Replay d1 (out/turnstile-replay/d1-trace.txt, runs/d1): the FIRST challenge (mipky, the one that passes) is the
  wait, not only the /login one. Its VM work ends at ~6.7 s (eb POST, pat 401, brunhild probe); the live recording
  rec2 shows the same gap (pat at +8.5 s, then nothing until the parent's fo POST at +60.4 s, 0008.meta/0009.meta
  mtimes). The overrun is not needed for the stall.
- Every promise page code awaited or then()ed in that challenge settled by 6.74 s: no T without S before 58 s. So it
  does not wait on a promise (fetch, crypto.subtle, worker reply) that we never settle.
- 10-58 s: only periodic work. The widget's setInterval ticks (inline script 1:1:150491 and 1:1:91286 in the widget
  frame, 1:1:120807 and 2:2659 in the orchestrate page), the "food"/"meow" heartbeat (api.js 2:20546 -> frame 1:3716).
- At 11.69 s the widget's 1:1:91286 tick calls ilb (1:1:464800), which does addEventListener("click", ...) on a
  Node in the widget frame, and z8 (1:1:512839) posts a message to the parent. Nothing else is registered after it.
  Reading: the widget switched to its interactive step and waits for a click. Checking next what was posted and
  which node got the listener.

### #169 checkpoint 2 (2026-11-04)

- Correction to checkpoint 1: the click listener registered at ~11.7 s belongs to the overrun
  "feedback" link (feedbackOrigin 'overrunning'), not an interactive checkbox. It is not the wait.
- Finding A (fixed in the tree, uncommitted at this point): a frame's realm had no DOMException.
  QuickJS-ng adds it only to the first context of a runtime; frames share their page's runtime.
  The widget's `history.replaceState({}, '', 'https://example.org/')` probe threw TypeError
  "not a function" (prelude.js:65 domError) instead of SecurityError. Fix src/c/js_seam.c page
  creation (JS_AddIntrinsicDOMException when the realm lacks it); red/green in tests/test_browser.c
  frame_dom_exception_cases (logs/135427-169-red-browser.log 228/4/0, logs/135650-169-green-browser.log
  232/0/0). Replay f1 with the fix still stalls: real, not the unblocker.
- Finding B (fixed, a real gap, not the unblocker): an iframe inserted by script with no src, an
  empty src or src=about:blank never fired load. HTML "process the iframe attributes" on initial
  insertion runs the iframe load event steps at once; Chrome and Firefox fire it inside appendChild.
  The widget sets `iframe.onload`/`onerror` on such an iframe (replay f6, H line from w1:1:388681)
  before appending it. Fix: js_dom_frame_attach (src/c/js_seam.c) reports a first insertion that
  needs no navigation; connect_subtree (src/c/js_dom.c) fires load on those after the subtree walk.
  Red/green test_browser frame_blank_load_cases (logs/141912-169-red2-browser.log 232/4/0,
  logs/142004-169-green2-browser.log 236/0/0). Replay g1 with it: same stall.
- Finding C (fixed, changes the widget's path): TextDecoder refused 'iso-8859-1' (blob.js:115
  RangeError inside the widget's worker-message handler, w1:1:631367). Encoding Standard: it, latin1,
  ascii and 11 more are labels of windows-1252. Fix in src/js/blob.js (labels + the 0x80-0x9F table).
  Red/green test_web_globals (logs/142401-169-red3-web_globals.log 503/2/0, logs/142506-169-green3-web_globals.log
  505/0/0). With it the widget no longer sends its `eb/.../chl_api_m` POST (replay g2): that POST
  was its error beacon for this exception.
- Still the wait (replay g2 and one live load live1 with all three fixes, 2026-11-04 ~14:30): live
  requests are fo, ci, pat, then nothing from the widget until api.js reports at ~60 s and the
  page retries. In the replay every promise the widget awaited has settled by ~7 s, every worker job
  has answered (brunhild rejected: IPv6-only host, no IPv6 route here), every timeout fired, and no
  on* handler or listener is left that the flow is known to need (the remaining ones are
  click/keydown/pointer*/wheel/touchstart input listeners and the feedback link). So the widget is
  not blocked on a callback this browser fails to deliver: its VM (T9 interpreting the fo
  response's program) decides not to post. My reading, not shown: the decision is data, made
  from what it collected.
- Remaining exception on the path: `Cg` (w1:1:270220, "is a function" guard) throws TypeError
  because `getExtentOfChar` is missing on the SVG text element it made (receiver's constructor
  is Object: no SVGTextContentElement interface). It happens in the same worker-message handler as C.
- Next step (not done): (1) SVG text interfaces (SVGTextContentElement.getExtentOfChar and
  friends) need real SVG text layout; no fake geometry. (2) To see the branch, trace T9's opcode
  dispatch around the last 300 ms of VM work (diag build only), or get a reference: the same
  claude.ai load in Chrome on the owner's PC with DevTools' network log, to name the request that
  should follow pat (expected: a second widget fo POST) and its delay.
- Other gaps seen (U lines, widget realm), not fixed, not shown to matter: window.frameElement undefined (spec: null cross-origin), document.visibilityState
  undefined (read by api.js oi), SVG getExtentOfChar missing, BroadcastChannel/Notification/
  RTCPeerConnection/permissions/OffscreenCanvas absent. brunhild.challenges.cloudflare.com is IPv6-only
  and this VM has no IPv6 route (curl: could not connect), so that probe fails here regardless.
- Gates for the three fixes (one commit): host suites logs/142752-169-host-suites.log, every suite
  failed 0 (browser 236/0/0, web_globals 505/0/0; html5lib_tokenizer skips its 60 xmlViolation
  cases as always; wpt_fast 273/265/0 with regressions 0, improved 17), clang 22.1.8, no Node.
  Speedometer logs/145413-169-speedometer.log: 20/20 done true, no error. ASan+UBSan deferred
  (owner 2026-11-03).

## #173: what holds the widget's second fo POST (2026-11-04, branch ciimg from main 0fd84df)

Reference: reports/sahibinden/2026-11-04-owner-chrome-reference.txt (Chrome 156 solves in ~4.3 s; its second widget fo
POST, 90 KB, follows the ci image by ~2.3 s through a Promise.then chain that shares function `e`, frame col 644583,
with the chain that loaded ci). Diagnostics only under out/c173 (out/c173/diag_patch.py: stderr `D173` lines for
img.src/load/error/decode, getContext, drawImage, getImageData, toDataURL, and the C frame-image path; applied to the
tree for a build and reverted, never committed). Replay of #169's live1 recording
(~/projects/browser-wt/twait/out/c169/live1/rec, read in place) through tests/measure/turnstile-replay.

- Checkpoint 1 (replay r1/r2, out/c173/r2/trace.log): the widget frame does `new Image()` with src .../h/g/ci/...
  (detached, never inserted) and gets **error**, not load: `img error ... state=[true,0,0]` 6.5 s later (4 s answer
  inside a 9 s core-thread run). The C path: tab_frame_image_answer (src/c/browser_tab.c:1249) status 200, 2096 bytes;
  the decode worker answers DECODED_BROKEN (browser_tab.c decode_main), js_tab_frame_image_settled
  (src/c/js_seam.c:2841) marks it broken and fires error.
- Why broken: the ci body (rec 0007.body, Content-Type image/png) is a PNG whose IHDR is valid (62x32, 8-bit gray, CRCs
  all valid, one tEXt chunk `r`) but whose IDAT is not a zlib stream (first bytes 01 e0: CM 1, FDICT set, header check
  fails; Python zlib and raw inflate both refuse it). stb_image: stbi_info_from_memory succeeds (62x32), stbi_load fails
  "bad zlib header" (out/c173/stbprobe.c). image_decode (src/c/image.c:120) then answers IMAGE_DECODE_BROKEN.
- What the spec says (HTML, images.html "update the image data" and the img decode() steps, read 2026-11-04): an image
  is *broken* only when "it cannot even decode the image enough to get the image dimensions"; when the dimensions can be
  determined and all data has arrived it is *completely available* and `load` fires. Undecodable pixel data is reported
  by decode(), which rejects with an EncodingError "if decoding fails, for example due to invalid image data". So a
  browser fires load with naturalWidth 62 / naturalHeight 32 for this file; we fire error with 0 x 0. That is the
  difference on the step that precedes the second fo in Chrome's initiator chain. My reading, not yet shown by a run:
  this is what holds it.
- Canvas: the widget's 2D canvas work in this frame (fingerprint draws, getImageData of 1x1..257x158 canvases) never
  draws the ci image (no drawImage of an IMG in r1/r2). The canvas has no pixels (src/js/canvas.js:8), a known gap,
  not on the ci step.
- Checkpoint 2, the fix (red then green). image_decode (src/c/image.c) answers IMAGE_DECODE_SIZE_ONLY with the natural
  size when stbi_info reads the header and stbi_load refuses the pixels; image_install takes such a decode as the new
  IMAGE_UNDECODABLE state (src/c/image.h: sized and loaded, never painted, 0 decoded bytes); the decode worker passes it
  as DECODED_SIZE_ONLY to both the top-document and the frame path (src/c/browser_tab.c decode_main,
  tab_image_decoded), so load fires there as for decoded pixels. native.imageState gains a 4th field, undecodable
  (src/c/js_web.c native_image_state), and HTMLImageElement.decode() rejects with EncodingError for it
  (src/js/prelude.js decode). Layout sizes it as any image with a known size and paints nothing (layout.c only
  paints DECODED/UPLOADED). Tests: tests/test_images.c undecodable_pixels_keep_their_size (red: `status 2 natural 0x0`,
  logs/161620-173-red-images-browser.log, images 73/1/0), tests/test_browser.c size_only_image_cases (5 checks red:
  `frame error,top error`, browser 236/5/0, same log); green logs/161900-173-green-images-browser.log (images 74/0/0,
  browser 241/0/0: `frame decode EncodingError,frame load 3x2,top decode EncodingError,top load 3x2 true`).
- Checkpoint 3, what the IDAT is: not garbage. Its bytes are a raw DEFLATE stream with no zlib wrapper: `01 e0 07 1f f8`
  is a final stored block of LEN 0x07e0 = 2016 = 32 rows x (1 filter byte + 62) (NLEN its complement); the live
  sahibinden ci (20x17, 437 B) starts `01 65 01 9a fe`, LEN 357 = 17 x 21. So the pixels are there for a decoder that
  skips the zlib header; zlib (and stb) require it (RFC 1950; PNG says the IDAT stream is zlib). Whether Chrome's PNG
  decoder accepts it is not known here (not measured: no Chrome on this VM). The widget never draws the image (no
  drawImage of an IMG, no decode() call in r1-r4 or the live runs), so its pixels are not read by any path we saw; its
  load/error and natural size are.
- Checkpoint 4, does load unblock it: no, not alone. Replay r3/r4 (fix + diagnostics, out/c173/r3, r4): ci now loads
  (`img load ... state=[true,62,32,true]`), the widget's VM runs its load listener (r4 trace.txt 14731.8, fn
  :1:117618, then promise reactions :1:117680, two iframes created and appended at 14899/14916 (sources not traced)), then only the
  900 ms "meow"/"food" heartbeats until api.js reports at ~58 s. Live sahibinden loads with the fix (out/c173/live1
  90 s, live2 180 s, one at a time, 16:27 and 16:31): 5 widgets. 3 of 5 never requested ci at all (fo, then pat and
  brunhild, then nothing: the #169 stall); 2 of 5 requested ci after a 5-9 s VM run (live1 widget 2: ci 437 B, load
  at +77 s; live2 widget 3: ci, load at +135 s) and then sent nothing in the 12 s and 45 s left. So in our runs the
  second fo is not held by the image event alone. Chrome orders pat -> brunhild -> ci (+0.17 s); ours does ci before
  pat/brunhild when it does it at all, after a multi-second VM run on the core thread (the #154 overrun: Chrome's
  whole ci-to-second-fo gap is 2.3 s).
- Seen on the way, not fixed: favicon.ico (an ICO, 15 KB, three PNG/BMP entries) fires error in ours, load in Chrome
  (owner's HAR: chl_page's new Image() for /favicon.ico). stb has no ICO; an ICO's directory gives the size, so it is
  the same "size known" rule plus a format we do not read.

## #176: page JS recursion depth: "Maximum call stack size exceeded" on claude.ai/login (2026-11-04, branch jsstack)

- What overflowed: vendor-frame-DHONXWqD.js (React 19.2.4) 8:100092 is `ul(t,e)` inside `cl`, React's
  recursivelyTraverseMutationEffects; `ul` (commitMutationEffectsOnFiber) calls `cl` back. Two JS frames per level of
  the fiber tree, so the commit phase needs stack in proportion to how deeply the page's components nest.
- Why ours and not Chrome: the page runtime never set a stack size, so QuickJS's JS_DEFAULT_STACK_SIZE (1 MB) applied,
  on a core thread with 16 MB (all three skins). QuickJS-ng spends ~1 KB of C stack per JS call on Linux and ~1.5 KB on
  Windows (JS_CallInternal's frame, plus its alloca'd locals and operand stack; Win64 adds shadow space and saves
  xmm6-15), where V8 frames are tens of bytes.
- Measured (out/c176/stackdepth.c, -O2 zig cc; Windows = the qjs objects 2c2ef19 shipped, run under wine 10.0;
  deterministic, one run each):

  | JS limit | Linux simple / react-shaped | Windows simple / react-shaped |
  |---|---|---|
  | 1 MB (before) | 1007 / 457 | 710 / 331 |
  | 8 MB (now)    | 8065 / 3666 | 5697 / 2660 |
  | 12 MB         | 12098 / 5499 | 8546 / 3991 |
  | V8, node v24.22.0 default stack (Chrome's engine and default) | 12518 / 3681 | |

  [logs/211622-176-stackdepth-linux.log, logs/211639-176-stackdepth-windows-wine.log, logs/211632-176-node-depth.log]
- Decision: the limit comes from the calling thread's real stack (src/c/js_seam.c set_stack_limit, at runtime creation
  and every js_budget_begin): half of what is left below the caller, capped at 8 MB (PAGE_JS_STACK_BYTES). On the
  16 MB core threads that is just under the cap (8025 KB measured on the Linux core thread, diag-load2): V8's react-shaped depth on Linux, 72 % of it on Windows. Not 12 MB: on
  a 16 MB thread that leaves 4 MB for the native code page JS calls into after QuickJS's last check (layout of a
  512-deep DOM, regexp, JSON, structured clone at 1000 levels), and nothing measured needs it yet. Not a fixed number:
  a fixed limit is only safe for one thread size. Measured: 1 MB of JS on a 1 MB thread (a JVM thread's default,
  the JNI tests) died with SIGSEGV instead of RangeError; half-of-what-is-left throws RangeError there
  (tests/test_js_seam.c recursion_unbounded_is_range_error_on_1mb_thread).
- The thread's stack bottom (os_thread_stack_low in src/c/os.h / os_windows.c: pthread_getattr_np, macOS
  pthread_get_stackaddr_np - size, Windows GetCurrentThreadStackLimits) is asked once per thread: glibc answers for the
  main thread by reading /proc/self/maps.
- Workers keep their fixed 3 MB on a 4 MB thread (src/c/js_worker.c:37-38): both numbers are theirs.
- Not verified: GetCurrentThreadStackLimits on real Windows (documented to return the reservation; the exe was not
  run on Windows); the fiber depth claude.ai/login actually reaches: both live loads (diagnostic build) stayed on the
  Cloudflare challenge (#177's stall), so the sign-in page's React never committed here.

## #187: claude.ai/login under wine: the SyntaxError was gzip bytes run as script; the 15.4 s gap is not explained (2026-11-05)

Inputs: ~/projects/browser-wt/wine/out/c184/live2 (HAR, error log, per-thread CPU), read in place, nothing copied. Live loads of
https://claude.ai/login for this item: 2 (Linux, diagnostic QuickJS, out/c187/live-loads.txt), both stayed on the Cloudflare
challenge ("Just a moment..."), so the sign-in page itself was never reached here. Scratch and diagnostic builds: out/c187, not committed.

**(A) What the SyntaxError was.** `js-uncaught https://claude.ai/login native | SyntaxError: unexpected token in expression: ' '` came at
+21.3 s, the moment https://s-cdn.anthropic.com/s.js (19660 B in the HAR, fetch at +20.5 s, 781 ms) finished. That file is gzip-stored on
Google Cloud Storage: `content-encoding: gzip` and `x-goog-stored-content-encoding: gzip` come back even from a request with no
Accept-Encoding (curl, checked), 19660 B on the wire, 57981 B inflated. The Win32 skin asks WinHTTP to inflate with
WINHTTP_OPTION_DECOMPRESSION and ignored the answer. Measured under wine 10.0 (out/c187/winhttp_probe.c): WinHttpSetOption returns FALSE,
GetLastError 12009 (ERROR_WINHTTP_INVALID_OPTION), the body is 19660 B starting 1f 8b, the Content-Encoding line is still there, with or
without an explicit Accept-Encoding header. So the core got gzip bytes and evaluated them: the "token" the message prints is the NUL
terminator QuickJS reads past the end (length 1, shown as a space). Not a parser gap: compiling the inflated file with our QuickJS passes
(out/c187/compile on out/c187/scripts/s-decoded.js: ok), the gzip file fails; node was not needed.
Linux was never affected (linux_http.c inflates itself). Real Windows 8.1+ accepts the option, so the owner's Windows exe is probably fine:
not verified. Windows 7 and wine refuse it.
Fix: src/c/content_encoding.c (content_encoding_undo, tests/test_content_encoding.c, 11 checks, red first: 6 passed 5 failed against a
stub) inflates a buffered answer with stb_image's zlib (already linked by image.c) when the option was refused, and takes the
Content-Encoding and Content-Length lines off, as linux_http.c does. gzip (FNAME/FEXTRA/FCOMMENT/FHCRC handled, first member only),
zlib-wrapped and raw deflate. br is not touched. Wired in src/win32/win32_platform.c fetch_main; scripts/build-windows.sh lists the file.
Under wine, same code in the shape of the skin's fetch (out/c187/fix_probe.c, zig cc, wine 10.0): option refused 1, body 19660 B
before, 57981 B after, byte-identical to `gunzip` of the same download (cmp), compiles in our QuickJS.
Not covered: a streamed answer (EventSource, fetch body streams) when the option is refused still arrives encoded; no decompression
size cap (stb allocates what the stream says; WinHTTP's own would too); the exe itself was not driven end to end under wine: typing
into the URL bar through synthetic X events sends ';' for ':' (wine ignores the Shift state), so three "http;//127.0.0.1;8188/" typings
reached the old exe as searches and made three google.com requests (the #186 bug, then unmerged in that exe), listed in out/c187/live-loads.txt.

**(B) The 15.4 s gap: not explained.** From the HAR (live2/network-tab1.har): document +0 (624 ms), index-fBQt1y8h.js + three stylesheets
+0.6 s (the CSS files are 225 KB and 2.09 MB), then nothing until +16.088 s, when 33 requests start within 20 ms (edge-api, the CSS
again as fetch(), main.js, hCaptcha api.js, workers): one task started them. The four hcaptcha /captcha frames answering 403 are at
+21.05 s, after the gap, so they are not what it waited for. Per-thread CPU (live2/cpu.txt through the c184 cpu_summary.py): the core
thread 300-550 ms/s from +2 to +13.5 s, 20 ms/s from +14.5 to +16 s, 353 ms/s in the second after; a second thread 77-735 ms/s from
+2 to +13.5 s (4.9 s in all; which thread it is: not established, candidates in the source are the image decode worker
src/c/browser_tab.c:1002, the script-cache writer src/c/script_cache.c:440 and a page Worker). The VM has 2 vCPUs shared with other
workers and the wine server; the load during that run was not recorded, so "core at 40 %" does not show it was not starved. What the page
waited for (timer, promise, load event, worker message) is not determined: the Linux loads never left the challenge, so the sign-in
page's boot was not observed with a trace. Nothing in src/ changed for it. To measure it: a load that reaches /login with a trace of
timers, fetches and script-start/-end times (the c151 tracetree approach), plus loadavg sampled beside it.
## #185: honest minimal APIs the Turnstile widget read as undefined, and honest network timing (2026-11-05, branch tmin from main f3b0d2e)

Source of the list: #183's trace (NOTES "#183", branch tprof). Rule from the brief: only what a real standards browser on a
machine without that hardware or feature exposes. Never a made-up device, GPU name, battery or connection value.
Whether the missing objects were why no second widget-origin `fo` POST went out is a hypothesis (#183); step 9 below says
what the live load showed.

What landed (code in src/js/webapis.js, canvas.js, messaging.js, prelude.js; tests named in PROGRESS.md):
- `navigator.permissions` / `Permissions` / `PermissionStatus` (EventTarget). `query({name})` resolves `prompt` for
  geolocation, notifications, camera, microphone, push, persistent-storage; `clipboard-read` is `denied` and
  `clipboard-write` `granted` because that is what `navigator.clipboard` here really does (prelude.js, #133). Unknown
  name, missing or non-object argument: rejected TypeError. Never fires `change`. Not exposed-by-security: available on
  insecure pages too (Permissions is not [SecureContext]).
- `navigator.mediaDevices` / `MediaDevices` (EventTarget), secure contexts only (decided when `navigator` is first read,
  so on an http page `'mediaDevices' in navigator` is false): `enumerateDevices()` resolves `[]`, `getUserMedia()`
  rejects NotFoundError (TypeError when neither audio nor video is asked), `getSupportedConstraints()` is `{}`,
  `getDisplayMedia` absent. The `MediaDevices` interface object itself is global on insecure pages too (cheap; a page
  that probes the name finds a function but no instance).
- `WebGLRenderingContext`, `WebGL2RenderingContext`: interface objects only (constructor throws TypeError "Illegal
  constructor"); no constants, no members. `getContext('webgl' | 'experimental-webgl' | 'webgl2' | anything unknown)`
  already returned null (what Chrome returns with no GPU) and still does. `bitmaprenderer` also null.
- `CanvasGradient`, `CanvasPattern`: createLinearGradient / createRadialGradient / createConicGradient / createPattern
  existed as plain objects; they now return real interface instances. Nothing in canvas.js rasterizes, so stops are
  validated (offset outside [0,1]: IndexSizeError, non-finite: TypeError) and dropped; no first-stop fallback is needed
  because nothing is painted.
- `navigator.getGamepads()` returns `[]` (secure contexts only). Chrome returns four nulls, Firefox `[]`; the brief said `[]`.
- Trusted Types (W3C): `trustedTypes` (TrustedTypePolicyFactory), `createPolicy`, `TrustedTypePolicy` (frozen),
  `TrustedHTML` / `TrustedScript` / `TrustedScriptURL` (toString, toJSON, constructors throw), `isHTML` / `isScript` /
  `isScriptURL`, `emptyHTML` / `emptyScript`, `defaultPolicy`, `getAttributeType` / `getPropertyType` for the spec's
  default sink table (innerHTML/outerHTML, iframe srcdoc, script src/text/innerText/textContent, embed src, object
  data/codeBase, on* attributes). Sinks here stringify any value, so a wrapper works in innerHTML, insertAdjacentHTML,
  script.src/text, setAttribute (tested). NOT done: enforcement of `require-trusted-types-for` / `trusted-types` CSP
  directives (no CSP is read; any policy name any number of times except a second "default"), the default policy is
  never consulted by a sink, workers have no `trustedTypes`. `eval(trustedScript)` evaluates the script's text (direct and
  indirect): a runtime hook in the vendored QuickJS (JS_SetEvalObjectHook, VENDORED.txt "#185") asks the page whether the
  object is a TrustedScript (js_web.c js_web_eval_object_hook); `Function(trusted)`, `new Worker(trustedScriptURL)` and the
  DOM sinks stringify it by themselves (tested). `iframe.srcdoc` as a property is not reflected at all in this engine (pre-existing; the test uses
  setAttribute). Unverified against the spec text: a policy callback returning null/undefined makes `createHTML` return
  null here; I recall the spec doing that but did not check it.
- BroadcastChannel (messaging.js): same-origin channels of one name hear each other within one tab, the top page and its
  same-origin frames, through `native.realmShared()` (hidden from page script). Data is structured-cloned on the way in
  and again into each receiver's realm; delivery is a task on the receiver's own timers; the sender never hears itself;
  `close()` stops delivery and `postMessage` after close throws InvalidStateError. NOT done: another tab (tabs are
  separate runtimes; it needs the core to relay), opaque origins (an "null" origin shares with nothing), workers.
  A frame that went away leaves a registry entry whose function throws "page gone"; the next post drops it.

Deliberately absent (Chrome-only, non-standard; Firefox and Safari lack them, so a page cannot depend on them):
NetworkInformation / navigator.connection, NavigatorUAData / navigator.userAgentData, performance.memory, Keyboard /
navigator.keyboard, GPU / navigator.gpu, Navigator.getBattery (the brief: stays absent). Also left alone, not in the
list: OfflineAudioContext, RTCPeerConnection, RTCRtpReceiver, SpeechSynthesis, MediaCapabilities (media session part):
the brief's steps did not cover them.

Network timing (#183 Q2): `done_ms` was `browser_now` taken when the core handled the fetch-complete event
(netlog.c net_end), so a reply that arrived while the core ran a long script task counted the wait in the queue.
Now the posting thread (the platform's network thread, in browser_post_fetch_*) stamps the event
(FetchCompleteHead.posted_ms) and net_head / net_end use that stamp; `seen_ms` is the core's. The view prints
"(seen +N ms)" after the duration and a note in the timing block only when seen_ms - done_ms > 50 ms
(NET_SEEN_LATE_MS). Measured by the fake slow core in tests/test_network.c timing_cases: a reply 300 ms after the
request behind a 900 ms script task read head 1028 / done 1029 ms on the old stamp (log -185-red4.log) and is now
within 250..600 ms of queued with seen at least 300 ms later (log -185-green4.log). One run each, loopback server, not
a benchmark. `sent_ms` is still the core's (it is the core that hands the request over). HAR export times come from
the same fields, so they changed too.

### #185 what the live loads and replays showed (steps 8-9; this is the part that was NOT in the brief)

- Live load 1 (2026-11-05 10:32, dev build of this branch with items 1-8, 100 s, Linux, private Xvfb; trace
  logs/*-185-live1-trace-redacted.log): the widget frame loaded (GET challenges.cloudflare.com .../turnstile/f/av0/rch/o3nmu/...)
  and then the console printed "[Cloudflare Turnstile] Unhandled error: Uncaught TypeError" with the stack
  rG <- I <- w$ <- hX <- x: no request from the widget at all, only the outer sahibinden fo, and the page reloaded
  through /cs/checkLoading in a loop. That is WORSE than main: the item's own change had broken the widget.
- Live load 2 (10:40, diag build = this branch + tests/measure/turnstile-replay/harness.diff + twait's diag_patch.py, recording
  to out/c185diag/rec-live2, never committed): same TypeError, recorded. Offline replay of that recording: this branch
  throws it every time; main (same recording, same harness) does not. Bisect by rebuilding the prelude (replays A..E, each
  one build + one replay): not WebGL names, not navigator.permissions / mediaDevices / getGamepads, not BroadcastChannel;
  the Trusted Types globals alone reproduce it (E). Instrumenting the TT objects (F..I): Cloudflare's script installs a
  `default` policy and a random-named one with three identity callbacks, then eval()s `policy.createScript(source)`
  (source: a decoder function `_b47a...`) and builds a Worker from `policy.createScriptURL(blob:...)`. eval of a
  non-string returns the argument, so the decoder never existed and the VM's "is a function" guard (rG) threw an
  argument-less TypeError. Replacing eval with a stringifying wrapper made the error go away (I), which named the sink.
- Fix: the eval hook above. Replay J (the final tree, diag build, same recording): no TypeError; the widget frame now
  POSTs to its own origin, `challenges.cloudflare.com/cdn-cgi/challenge-platform/h/b/fo/...` three times (the replay answers
  "(none)": the recording was made by the failing build and holds no such response), which neither the failing build
  nor main's replay of this recording does. That is the "second widget-origin fo" request the brief hoped for, seen in the
  REPLAY ONLY. It is not a live result: both allowed live loads were spent finding the TypeError, so I have not seen
  Cloudflare accept it. Whether it does is open (hypothesis).
- The brief's cause hypothesis ("missing objects are the lead") is NOT supported by this: with every object from steps 1-7
  but Trusted Types, main's behaviour did not change (replays A, B, D); the one thing that changed the widget's path was the
  Trusted Types global existing, because the widget then takes its Trusted Types branch (and that branch needs eval to
  accept a TrustedScript). Not measured: what the widget does when the other objects are present and Trusted Types is not, live.
- Logs: out/c185diag/{A..J,mine,ctl}.log and runs/*/console.txt (untracked, they hold recorded sessions); live-load ledger
  logs/185-live-loads.txt (2 of 2 used).

## #189: the gate before the Turnstile widget's second `fo` POST (read-only analysis, 2026-11-05, branch gate from main 9f92712)

Nothing under src/ changed. Diagnostics only under out/c189 (worktree ~/projects/browser-wt/gate; recordings carry cookies and
tokens, never copied or committed): CHECKPOINT.md (step log), live1-rec (the one live load), diag_patch.py (JS and C diagnostics
applied to a COPY of the tree), instrument.py (source rewrite of the recorded widget frame document, replay only), deobf.py,
replay.sh, src/frame-inline.js (the widget frame's inline script as recorded, 619,774 chars on one line, so stack columns are
its offsets) and src/frame-lines.js (string table decoded, one statement per line, for reading). Live loads: 1 of 1 on
sahibinden (logs/189-live-loads.txt) PLUS one unintended live request: out/c189/run_probe.sh's first version passed a file://
path as the browser's argument, the browser took it for a search query and loaded google.com (HTTP 429 page); no sahibinden
or Cloudflare traffic, nothing sent but the query, script fixed (offline synthetic recording since).

OBSERVED (live1 and 12 offline replays of it):
- Live: widget frame fo (2.0 MB reply), pat 401 (body "J"), brunhild fails, no ci, no second fo, api.js "crashed" at 60 s.
  Same in every replay of that recording.
- The widget's own createScript policy never carries code: each ~550 ms tick it builds a 1,337,359-char string of spaces ending
  `0, /.*honk.*/, <ms>` and eval()s it (eval of that string costs ~4 ms here, ev1 probe). The code is the frame's inline script
  plus bytecode.
- fo sender is `JN(H8,H6,H7,Ha)` (frame-lines.js:8812, inline col 521127..526375): `new XMLHttpRequest`, open("POST") through the
  `gh` call-wrapper (col 39962), our stack for the first fo is gh <- JN. JN's only call site outside itself is
  SW() case "2870" -> inner case "3710": `setTimeout(JN, ...)` (frame-lines.js:8500): that is the FIRST fo. Inside JN,
  ontimeout / error paths re-enter JN (8842, 8853).
- JN's onreadystatechange decodes the reply (`SY(responseText)`): text starting `window._` -> `new Function(..)(H6, JN)`; otherwise
  `Hl = _4701050c...(reply)` which is `new uT(reply).run(0, ..)` and then `Hl(H6, JN)` (frame-lines.js:8880-8890). So stage 2
  is BYTECODE run by a VM (uT.run, dispatch loop uI at inline col 352277, one handler function per opcode, Hbb/djb are the call
  ops) and it receives JN as its sender. A second `fo` can only come from stage-2 bytecode calling that argument. The call
  sites are bytecode data inside the 2 MB reply, not source text; there is no further call site in the JS.
- Structural equivalents of the Chrome chain (by position and role, my mapping, not proven): w1 = JN; WG (203093) = Hl (201058..,
  appears as Hl@203334 in our stacks); run/mT = uT.run / uI; cdb = a call-op handler (Hbb, djb). `my`/`Vz`/`e` (Promise.then
  resume) = the `.then(function(ke){return Hl(kw,kW,ke)})` continuations the bytecode registers.
- Stage-2 API sequence in the replay (every call through the VM's generic call helper `I`, logged; out/c189/runs/r7): worker
  postMessage with `fetch(pat..)` .then .then .catch; worker postMessage `try{fetch(brunhild..)}` .then .catch; createElement
  iframe, querySelector script[nonce], createElement iframe/div/script, eval("0"), contains/removeChild, history.replaceState
  (throws SecurityError, as in Chrome); then NOTHING except the 550 ms tick. No `Image`, no `/ci/`, no call with target JN.
  The strings "pat", "ci", "Image" are not in the frame source at all (they live in the bytecode).
- Worker replies: environment {platform, languages, hardwareConcurrency 2, deviceMemory 2, userAgent}; pat {status 401, ok 0,
  body "J"}; brunhild {error: "TypeError: Failed to fetch: <our detail>"}; a 5 s worker timer message. (out/c189/runs/r8)
- Throws seen by the engine trace (X lines) in the widget: "ArrayBuffer object expected" at workerStart x4 = value_bytes trying
  ArrayBuffer first then a typed array (4 workers do start: D189 WORKER lines), harmless; String.fromCodePoint(-1) RangeError
  = a deliberate probe (x3 in the VM, args [native fromCodePoint, String, -1]); replaceState SecurityError. No uncaught error.
- Reads of undefined by the widget (U lines, runs/r6/diag.txt) at ~6 s in the collector `feb` (inline col 214141):
  window.clientInformation, window.frameElement (spec: null), window.Notification, PerformanceNavigationTiming.serverTiming,
  navigator.storage, performance.memory (Chrome-only), RTCPeerConnection, navigator.userAgentData (Chrome-only). The 90 KB
  second body in Chrome is most likely this collection; whether missing values stop it is NOT shown.
- Timer tick: eval stub timestamps advance 552.7 ms per 560.3 ms real tick = 7.5 ms drift per tick, 489 ms after 40 s (light
  build, out/c189/runs/r12). Date.now == performance.now in main and in a frame (clk2/clk3), timers accurate to ~0.5 ms idle
  (tm1). My first dump of the 1.3 MB source each tick cost 35-40 ms and made the drift 42 ms/tick and fired the widget's
  `overrunBegin` at ~12.7 s: that was my instrumentation. The earlier "overrun" in #169 may have the same cause (not checked).

EXPERIMENTS (offline, diag-tree copies only, nothing sent anywhere):
- fetch rejection text made exactly "TypeError: Failed to fetch" (Chrome's), everything else equal (diag3, r9): replay still ends
  after pat + brunhild; no ci. So the brunhild error text alone is not the gate.

NOT FOUND: the exact condition. It is a branch inside the stage-2 bytecode after the pat and brunhild replies; the replies are
consumed (the continuation runs a few dozen ops, out/c189/r10_events.pkl) and then the flow ends with no further API call.
What would find it: trace the uI dispatch with operand values for the compare/jump handlers across the continuation
(handlers named in out/c189/opmap.pkl; the instrument.py "OP" line is the start) and diff against a Chrome run of the same
h/b script (the owner's 2026-11-05 Chrome network log is not in reports/). Candidates to test one at a time, none shown:
the undefined reads above; the worker environment values (deviceMemory 2, hardwareConcurrency 2, a UA without engine tokens);
a time budget between steps (our VM needs ~5 s from fo reply to pat where Chrome needed 0.5 s).
No standard-API fix is named because no value was shown to be read wrongly.

## #190: compat cleanup after #189, file: loading, ua=chrome consistency (branch c190 from gate a83bdeb, 2026-11-05)

Steps in the order of the brief. Raw counts are in PROGRESS.md; red-first evidence is there too.

1. navigator.storage (src/js/webapis.js, prelude.js navigator, secure contexts only: `'storage' in navigator` is false on http).
   estimate() = {usage, quota}. usage is what this browser really holds for the origin: Web Storage bytes (key + value, local + session,
   js_web.c native.storage op 6, the same sum storage_set weighs). quota is 2 x STORAGE_ORIGIN_QUOTA = 10,485,760: the two caps storage_set
   enforces (5 MiB per origin and area). Nothing else is quota-bearing (no IndexedDB, no Cache API here) and nothing is persistent
   (localStorage is memory), so persisted() and persist() resolve false. Not in workers.
2. Notification (webapis.js): interface exists (EventTarget), Notification.permission "denied", requestPermission() resolves "denied"
   (callback form too), `new Notification()` and `Notification()` throw TypeError. permissions.query({name:'notifications'}) is now
   "denied" too (it said "prompt"; the pair disagreeing is a known headless tell). The missing-API console tests used Notification
   as their example of a missing API; they use BarcodeDetector now. Not in workers.
3. serverTiming (prelude.js): PerformanceResourceTiming.prototype.serverTiming, PerformanceServerTiming {name, duration, description,
   toJSON}. There are no resource entries (fetches are timed by the shell), so only the navigation entry has headers: the top
   document's Server-Timing lines are joined with ", " in browser_load.c document_answer (cut at 1023 bytes), handed over before
   js_tab_navigate (js_tab_set_server_timing), parsed on first read, frozen, the same array every read. A frame's navigation entry reads
   [] (the tab keeps only the top document's copy). Metrics without a token name are dropped, dur that is no number is 0.
4. window.frameElement: NOT reproduced as undefined in any window the engine makes (top, same-origin and cross-origin frame, srcdoc,
   nested, a scratch iframe under documentElement with sandbox="allow-same-origin" after document.open/write/close, the widget's own
   `kw.contentWindow.frameElement === kw` check at frame-lines.js:3578). The #189 U-line "Object/Window.frameElement" has class Object and
   constructor Window: that is Window.prototype (and clientInformation on the same kind of object), where undefined is right: Window is a
   [Global] interface, its attributes live on the window itself. Tests pin all of it (js_frames: scratch frame, every context).
   Left alone, worth knowing: our frameElement is a data property (`Object.getOwnPropertyDescriptor(window,'frameElement')` has value/writable,
   Chrome's has get); and window.frames is the window itself, so window.frames[0] / window[0] are undefined and window.length is not the frame count.
5. Loading files. Cause of #189's google.com request: url_from_typed had no file case, so "file:///..." and "/path" were words. Now
   (src/c/url.c) file:///x, file:/x, file://localhost/x, /absolute/path and C:\x or C:/x become file:///... (a typed path is literal text: space,
   '%', '?' and '#' are percent-encoded; a typed file: URL keeps its own escapes); other hosts (file://server/x) and file:relative stay searches.
   The skins need no change: the Linux command line posts tab.new with the argument and that reaches url_from_typed (linux_platform.c:793,
   browser_commands.c run_tab_new). The core reads the file itself (browser_fetch.c send_hop, file_read_all, 32 MiB cap), type by extension
   (html, css, js, json, svg, images, fonts, wasm; anything else text/plain so it is shown, not downloaded), so no platform fetch and no net
   thread. Who may: a navigation (its URL came from the URL bar, the command line, or url_resolve) and a page that is itself a file (url_resolve
   keeps file: links only from a file: base). A web page's own fetch(), XHR or <iframe src> naming file:// is refused in send_hop ("a web page
   cannot read local files"): those URLs come from page script. Not done: directory listings (a directory load fails with an error page), JS
   fetch/XHR from a file page to other files, Android (not touched; it passes typed text to the same core call).
6. ua=chrome audit. Every request the core sends ends in send_hop and takes its User-Agent from user_agent_for (browser_fetch.c:218):
   - a top navigation, per hop, by that hop's host under the load's config;
   - a load's sheets and scripts by the PAGE's final URL host;
   - everything else (frame documents, fetch/XHR/EventSource/media/image requests of the page and its frames, worker scripts and their
     fetches, module imports, sync XHR, downloads) by tab->user_agent, which is the page host's decision taken when the page was shown
     (browser_load.c:426). So the HOST THAT DECIDES FOR A FRAME'S REQUESTS IS THE TOP PAGE'S, not the frame's: with
     "site sahibinden.com ua chrome" the challenges.cloudflare.com frame, its XHRs and its workers all say Chrome; "site challenges.cloudflare.com
     ua chrome" alone does nothing for a sahibinden page. navigator in page, frame and workers comes from the same decision
     (page_environment, copied to frames and workers). Test: tests/test_browser.c ua_probe (127.0.0.1 page, localhost frame, XHR, fetch, image,
     a worker in each, server log of every request's UA): global chrome, page-host chrome, frame-host chrome alone.
   One leak found and fixed: the Chrome environment kept the skin's navigator.vendor, which the Android skin sets to "" (an honest field), so
   a "Chrome/153" UA sat over vendor "" (browser.c environment_chrome now sets "Google Inc."; Linux and Windows skins already did).
   Not leaks: SharedWorker does not exist; WorkerNavigator has no vendor (HTML marks vendor/productSub/vendorSub [Exposed=Window]);
   navigator.platform stays the real one on every skin (Linux x86_64, Win32, Linux aarch64) which agrees with the UA tokens except that Chrome on
   Android says "Linux armv81"; no Sec-CH-UA and no userAgentData, as the brief says. The Linux and Windows HTTP layers add no UA of their own
   (the core's header list always has one). The initial blank page of a tab, made before any decision, has the process environment (Chrome's).
7. One live load (global ua chrome, Linux build out/browser-dev-linux made from c190 after steps 1-6, 100 s, https://www.sahibinden.com/,
   logs/190-live-loads.txt, out/c190/live-chrome/out.log; the recording hook of #189 is not in this tree so request headers were not
   recorded, the order and statuses are from --trace). Order (statuses): GET / 403 -> chl_page orchestrate 200 -> POST sahibinden fo 200
   -> favicon, api.js 200 -> widget frame page 200 -> POST widget fo (challenges.cloudflare.com) 200 -> GET ci 200 -> GET brunhild (connect error)
   -> GET pat 401 -> POST sahibinden fo 200 -> GET / 302 -> GET /cs/checkLoading 403 -> a second challenge cycle: orchestrate, api.js, sahibinden fo,
   widget frame page, widget fo, brunhild (connect error), pat 401, cut by the 100 s limit. Against NOTES "#189" (honest UA: widget fo, pat 401,
   brunhild fails, no ci, no second fo, "crashed" at 60 s): `ci` DOES appear now, before brunhild and pat; a SECOND fo from the widget origin in the
   same cycle does NOT (the second POST fo is sahibinden's own, after ci); the page then navigates, gets 403 again and starts over. "Turnstile Widget
   seem to have crashed" still printed. CAUTION: this build also has steps 1-3 and the vendor fix, so the change cannot be credited to the UA alone;
   with one live load allowed the two are not separable. Facts only: no clearance was obtained.

## #191: what may read a file: URL

The rule (src/c/browser_fetch.c send_hop) is by who asked. Allowed: a navigation's first hop (URL bar or command line), and the
markup subresources of a page that is itself a file (sheet, script, image, frame document/sheet/script/image), as Chrome allows.
Refused: everything a page's script starts (fetch, XHR, EventSource, workers, module imports: OWNER_NET, OWNER_STREAM,
OWNER_BLOCKING), downloads, and any redirect hop. Measured finding: the JS layer (src/js/net.js scheme check) already refused
file: in fetch, XHR, EventSource, workers and import(), so the leak the item described was not reachable from those; what was open
was the core's own wall under it (a direct OWNER_BLOCKING request from a file page read the file: red test
file_page_script_owner_cannot_read_file). Redirect to file: was already refused (url_resolve), now refused explicitly too.
Not fixed, not in scope: the prelude's URL getter turns file:///a/b into file://a/b for iframe.src, so an iframe of a file: URL
from a file page does not load at all today. When that is fixed, a file: frame must get an opaque origin (Chrome does), else the
parent reads contentDocument of any file. Also: the test server's distinct-path table (hits()) was 64 and full; now 128.

## #192 learn.microsoft.com (fixture learn-irasr, IRandomAccessStreamReference page, 1920x1017)

Fixture: tests/fixtures/sites/learn-irasr.* + tests/fixtures/loads/learn-irasr.map, recorded with curl on 2026-11-05 without cookies
(the Java Screenshot recorder no longer links: libbrowser.so lacks net_rows). Picture: `tests/site_probe --size 1920x1017 --raster
out.bgra` then `tests/bgra2png.py` (see the header of tests/site_probe.c). Text advances there come from the host platform's table, so
line breaks are approximate; the structure is what it shows. Before/after: reports/screens/learn-irasr-{before,after}.png.

- A (header, promo, cookie banner, footer squeezed into a 320 px left column) and C (right rail one letter per line, footer in the
  right column): ONE cause. Learn's sheet writes `grid-template-areas:"menu.main.aside"`; style.c grid_area_row split names at
  whitespace only, so the string was one name, no area matched, and every item auto-placed into column 1. Fixed (grid_area_row now
  ends a name at a dot); test grid_areas_names_split_at_dots_without_spaces. Header, hero and footer span the 5 columns again, the
  rail has its 320 px.
- E (breadcrumb "Le" + empty square, "Manage cookies" overprinted on the banner): both were consequences of the same grid
  misplacement; not present after A. The empty square left at the top of the left column is the TOC collapse button, whose
  icon is D.
- B ("This browser is no longer supported"): NOT fixed, needs an owner decision. index-docs.js (`Np=` near d$e) un-hides
  #unsupported-browser unless a list of 23 feature tests pass; the 22 others pass here (checked by evaluating them on the fixture),
  the one that fails is `typeof WebSocket=="function"`. WebSocket is deliberately absent (src/js/prelude.js header: so feature
  checks fail cleanly instead of half-working), and a real client is the multi-day F1 of the #126 write-up (framing, masking, close
  handshake, a Platform entry point and an implementation in the Android, Win32 and Linux shells). The cheap alternative is a
  WebSocket class whose connections always fail with error + close(1006). That is standard-shaped, but it makes the feature check
  say "supported" for something that cannot connect; I did not do it. Options: (1) real WebSocket item, (2) the failing
  class, (3) leave the banner (it is a dismissless banner at the top of every Learn page).
- D (icons are empty boxes): NOT fixed. Learn's icons are the `docons` icon font (@font-face with eot/woff2/woff/ttf, glyphs in the
  private use area); css.c:1274 skips @font-face whole, so the PUA characters get the fallback font's tofu. Needs web font
  loading in all three shells (fetch, decode woff2/woff/ttf, register a face by family, per-platform glyph lookup) plus raster.c
  glyphs from it: more than a day. The same gap affects every icon-font site (libgen's button label, F7 of the #126 write-up).

## #193 WebSocket (RFC 6455 + WHATWG WebSockets), a real client

Why: learn.microsoft.com un-hides "This browser is no longer supported" unless `typeof WebSocket=="function"` (#192 B); DDoS-Guard's
challenge also needs wss (#126 F1). A class whose connections always fail was refused in #192 and again here: it makes the feature
check say "supported" for something that cannot connect. So WebSocket is exposed on a platform only when that platform's
Platform.ws_open exists and connects; where it is NULL the global is absent and feature checks fail cleanly.

Design (written before the code, followed by it):

- **Sans-io framing module** src/c/websocket.c/.h: one connection state machine over a byte stream. The skin reads bytes from a
  socket and calls websocket_feed; the module parses the handshake answer (101, Upgrade, Connection, Sec-WebSocket-Accept via
  webcrypto SHA-1, subprotocol must be one that was offered, an extension is a failure because none is offered), frames (7/16/64-bit
  lengths, fragments reassembled, control frames between fragments, ping answered with pong, close handshake, text validated as
  UTF-8 -> 1007, reserved bits -> 1002, a MASKED server frame -> 1002, bad close codes -> 1002, message over the cap -> 1009) and
  appends what must go out (pong, close echo) to its out buffer; websocket_send/close add masked client frames (a fresh random
  mask per frame from os_random_bytes). Events (open, message, closed, error) go to a sink callback. Linux, host and Android use it
  as is; Windows does not (WinHTTP's WebSocket API frames for it).
- **Platform hooks at message level** (platform.h): ws_open(id, url, protocols, request headers), ws_send(id, binary, bytes),
  ws_close(id, code, reason); answers browser_post_ws_open / _message / _closed / _error. Exactly one `closed` per open, the way a
  fetch has exactly one answer; ws_close after closed is a no-op, so a race between the page and the network is harmless.
- **Core** (src/c/browser_ws.c): owns the table of sockets, id -> (tab, page serial, JS id). A socket belongs to the page that made
  it: navigation, reload, tab close and process end call ws_close(1001) and drop the entry, so no event reaches a later page (the
  page serial is checked on every answer, as for fetch). Policy before the platform is asked: ws/wss only (http/https mapped in JS),
  no file: pages, no ws: from an https page (mixed content; SecurityError in JS and refused again here), Fetch's "bad ports" refused,
  Cookie from the jar as a same-site top-level fetch would send it, Origin always, User-Agent as for the page; Set-Cookie of the 101
  stored in the jar.
- **JS** (src/js/net.js): the WHATWG WebSocket on EventTarget, queued to the core like fetch (NetRequest kind 5, native.ws), events
  delivered by a hook the way netChunk is.
- **Caps**: a message over 64 MB fails the connection (the frame module answers 1009); 255 open sockets per page, Chrome's number (it
  counts per host; per page is the simple bound that still stops a page opening thousands of threads). Past it the constructor
  succeeds and the socket fails asynchronously, as Chrome does.
- **Not here**: permessage-deflate (no extension is offered, so `extensions` is always ""), WebSocketStream, Workers (decided at
  the end of the item).

### #193 what landed, per platform (2026-11-10)

| platform | WebSocket exposed | evidence |
|---|---|---|
| host tests | yes, ws:// only (the host platform has no TLS; wss fails as a refused connection) | suite js_websocket 39/0/0 (tests/test_js_websocket.c, real sockets to tests/ws_server.py), suite websocket 72/0/0 (framing, tests/test_websocket.c) |
| Linux | yes, ws:// and wss:// (system OpenSSL, same trust store and name check as https) | linux_smoke `websocket` and `websocket_untrusted` (tests/linux_smoke/check.sh); suite linux_smoke 31 passed, 1 skipped (example_live, LINUX_SMOKE_OFFLINE=1) |
| Windows | yes, over WinHTTP's WebSocket API | built (zig 0.17.0, windows_compile 56/0/0) and run under Wine 10.0 with a fresh prefix: echo text and binary, close 3000 "from the page" clean (tests/wine_websocket.sh, logs/*-193-wine-run3.log). Wine is not Windows; not run on Windows |
| Android | yes as of #196 (see "#196" below); this row is what #193 shipped: NO | not built: libbrowser.so compiles with the new core (scripts/build.sh --dev, logs/*-193-build-apk-dev.log) but Platform.ws_open is NULL there, so `typeof WebSocket` is "undefined" (test websocket_absent_when_the_platform_has_no_client). Learn's banner stays on Android |

Measured or observed, not inferred:
- learn-irasr fixture at 1920x1017 (host platform): `typeof WebSocket` is "function", #unsupported-browser has display:none, the picture
  has no banner (reports/screens/learn-irasr-ws.png). One live load of the Learn page on the Linux build (out/c193/live-loads.txt):
  `typeof WebSocket=function banner=none`.
- Speedometer 20/20 done true, no error (logs/*-193-speedometer.log). tests/run.sh: suites failed 0 (logs/111059-193-run.log).

Decisions and sharp edges (all mine, written where the code is too):
- **Android left out.** The remaining work is a Java socket thread (SSLSocket with SNI, hostname verification through
  HttpsURLConnection's verifier, system trust) feeding src/c/websocket.c through four JNI natives (new/feed/output/free) and posting
  with the browser_post_ws_* the host and Linux use. Nothing in the core changes. It could be tested on the host JVM (tests/HostSkin.java,
  BrowserTest) against tests/ws_server.py, without the emulator. Not done because it is a separate piece of network code that this item
  could not run on a device, and the owner's rule is not to ship what cannot be exercised.
- **Mixed content is stricter than Chrome.** ws: from an https page is always a SecurityError, loopback included (Chrome 124+ allows
  ws://localhost). The brief said refuse; a page on https that wants a local socket cannot have one yet.
- **Windows deviations** (WinHTTP frames for us): `close()` with no code sends 1000, not an empty Close; a message is received whole
  in memory before delivery (fragments are joined by the skin, capped at 64 MB, 1009); the 101 answer's subprotocol and "no extension"
  are checked by the skin; UTF-8 in text messages is checked by the skin (1007). A send runs on the core thread and blocks if the
  network does (the other skins queue it to the socket's thread). win32_main.c now opens a URL given on the command line (it ignored it).
- **bufferedAmount** is raised by send() and lowered on the next task: there is no queue to observe below it (the platform takes the
  message in the same turn). It grows after close() without sending, as the standard says.
- **Close timeouts**: a Close the peer never answers is cut after 5 s and the page sees error + close 1006 (Linux, host, Windows).
- **One-socket-per-page ownership**: navigation, reload and tab close ask the platform to close each socket (1001) and clear its page serial; the entry
  stays until the platform's closed. An iframe removed from a live page does not close its sockets until the page goes (not done).
- **Workers**: not exposed (WorkerGlobalScope has no WebSocket). It would need the worker's request path (js_worker.c) to carry the
  four operations and the events back; not trivial, so left out.
- **Not measured**: any performance claim. Message throughput, memory per socket and thread cost were not benchmarked.
- **Not verified**: wss against a real server on the internet; TLS renegotiation inside a WebSocket on Linux (WANT_WRITE on a read maps to
  "wait for readable", which could stall a TLS 1.2 renegotiation); Windows behaviour outside Wine; permessage-deflate (never offered).

## #196 WebSocket on Android (2026-11-10)

#193 left Android without a client, so `typeof WebSocket` was "undefined" there and Learn kept its banner. This item adds it
without touching the core: `Platform.ws_open/ws_send/ws_close` now exist in src/c/jni_browser.c (skin_ws_*), calling
Browser.wsOpen/wsSend/wsClose.

- **Split.** Java moves bytes; src/c/websocket.c does everything else (handshake, framing, masking, UTF-8, close handshake), the same
  code Linux and the host tests run. Four natives: `wsNew` (state machine + queued upgrade request), `wsStep` (one input: feed bytes,
  text, binary, close, transport ended; returns finished / wake-the-core / phase), `wsTake` (bytes to write), `wsFree`. The answers go
  to the core from inside wsStep through browser_post_ws_*; no JNI call is made inside the sink.
- **Threads.** Per connection a reader (connect, TLS, read, feed) and a writer (applies the page's send/close, writes the state
  machine's output), so a stalled peer never blocks the core thread. One monitor per connection serializes natives. Browser.close()
  aborts every link first (waits for a step in progress, later steps are no-ops) and only then frees the core, so nothing posts into a
  freed core.
- **TLS.** SSLSocket over the connected socket with SNI (not for IP literals), system trust, and the endpoint identification
  algorithm "HTTPS", which makes the platform's trust manager do the name check. On Android that check is Conscrypt calling
  HttpsURLConnection.getDefaultHostnameVerifier(); I did not call that verifier by hand because on OpenJDK the default verifier
  rejects everything, so the host test could not have exercised it. Verification is never turned down.
- **Timeouts.** 30 s to connect and for the upgrade answer; a Close the peer does not answer is cut after 5 s (a timer closes the
  plain socket) and the page sees error + 1006, as on Linux. close() while connecting closes the socket; the reader answers error + 1006.
- **Test.** tests/WebSocketTest.java (suite WebSocketTest in tests/run.sh): libbrowser.so + Browser.java on the host JVM against
  tests/ws_server.py, through the whole core. Red before (passed 1 failed 11, logs/190202-196-red.log), then passed 12 failed 0:
  global exists, echo text, echo binary as ArrayBuffer (4 B and 70000 B), server close with code and reason, client close(3000) clean
  and seen by the server, refused connection (error then 1006), wss with a trusted certificate (echo), wss with a trusted certificate for
  another host (fails), wss with a certificate in no store (fails), and Browser.close() returning with a socket open.
  `websocket_absent_when_the_platform_has_no_client` (C suite js_websocket) is unchanged and still covers a platform without a client.
- **Not verified.** WebSocket on Android has run only on the host JVM: no emulator, no phone. Conscrypt's TLS, Android's DNS and
  network-change behaviour, and the real-device name check are untested. The JDK's SSLSocket stands in for Conscrypt's.
- **Not done.** No keepalive pings, no reconnect, Workers still have no WebSocket (as in #193).
