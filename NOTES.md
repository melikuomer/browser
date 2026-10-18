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
scripts, arenas per lifetime. Milestone 4 done (#28, out/browser-m4.apk): session persistence, stored pages with
revalidation, bottom toolbar. Pending: the owner's phone check (demo page, kill-and-reopen restore, swipes).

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

Download page: https://claude.ai/artifact/VRUyCgkY9esC5v5yf4Pi79 (private; republished from download-page/index.html by the daily-learn session on request)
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

