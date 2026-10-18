# Inbox

Owner messages for jobs on this project, newest last. Every job reads this
at start and again at each PROGRESS.md checkpoint; an entry overrides the
brief and JOB-RULES.md where they conflict. Jobs never edit this file; they
note "read inbox up to <time>" in PROGRESS.md.

- 2026-10-18 08:09 — Don't test with the emulator unless something truly
  can't be checked another way. Use host tests and static APK checks
  (apksigner verify, zipalign -c, aapt2 dump badging, llvm-readelf on each
  ABI's .so). If a device run is genuinely needed, mark the item blocked
  with the reason instead.
- 2026-10-18 08:17 — Save the full output of every build and test step to
  `logs/<HHMMSS>-<step>.log` (`set -o pipefail; <cmd> 2>&1 | tee <log>`)
  and link each log from its PROGRESS.md line. Start from your next step.
- 2026-10-18 16:20 — Performance-oriented, handmade style throughout
  (applies to milestone 3 now and to the milestone 1-2 code you touch):
  group objects by lifetime into arenas and cut malloc calls. Lifetimes:
  process (JS runtime shell, font-width table, tab list), tab (console text,
  history), page (DOM, strings, JS context and its objects, timers,
  selectors compiled for it), page load (network/response buffers, tokenizer
  state), frame (layout scratch, display list). Each lifetime gets one
  arena freed in one step; nothing inside it is freed individually. QuickJS:
  give the per-page runtime/context custom JSMallocFunctions backed by the
  page arena (size-class free lists inside the arena are fine, since its GC
  frees during the page's life); measure before choosing. Measure, don't
  assert: count malloc/free calls and peak bytes for loading a fixture page
  (example.com copy and the demo page) before and after, with a counting
  allocator hook or LD_PRELOAD shim on the host, and put the numbers in
  PROGRESS.md and NOTES.md next to the decision. Data-oriented structs,
  indices not pointers, no per-node allocation.
- 2026-10-18 17:09 — The project is now a local git repo (no remote). Commit
  after every green step and at the milestone end, per the new rule in
  JOB-RULES.md ("Commit locally after every green step"). Commits are how
  the owner gets progress reports.
- 2026-10-18 17:45 — First phone test of browser-m4 (owner's screenshot of
  google.com, Turkish): it installs, loads and renders; Turkish letters,
  links, title in the bottom bar and gesture insets are fine. Problems: no
  search box (no form controls yet), logo shows as "image" (no images
  yet), and an unexplained "73" drawn at the top right of the page.
- 2026-10-18 19:00 — PRIORITY, do this before continuing milestone 6, as
  its own commit(s): owner bug report on the m5 build: "Navigator not
  defined error" (no site named). Page scripts expect browser globals the
  page context doesn't have. Red test first (a fixture page whose script
  reads them and fails today), then add a baseline of web globals on
  `window` (window === globalThis, self, globalThis): `navigator`
  (userAgent matching the HTTP User-Agent header, language/languages from
  the device locale, platform, vendor, onLine, cookieEnabled=false,
  maxTouchPoints, hardwareConcurrency, deviceMemory, webdriver=false; no
  serviceWorker/clipboard/sendBeacon properties so `'x' in navigator`
  feature checks fail cleanly), `location` (href/protocol/host/hostname/
  port/pathname/search/hash/origin, assign/replace/reload, setting href
  navigates), `history` (length, back/forward/go; pushState/replaceState
  update the URL and the tab history without loading), `screen`,
  devicePixelRatio, innerWidth/innerHeight, scrollX/scrollY, scrollTo,
  `performance.now()`, requestAnimationFrame/cancelAnimationFrame (frame
  lifetime, cancelled with the page), atob/btoa, queueMicrotask,
  `localStorage`/`sessionStorage` (per origin; sessionStorage page-tab
  lifetime, localStorage in memory for now with a note that persistence
  is a follow-up), matchMedia (returns matches=false objects with
  addListener no-ops), getComputedStyle (display only), console.warn/
  error/info/debug. fetch and XMLHttpRequest stay out of scope; define
  neither so feature checks fail cleanly. Also: every uncaught
  ReferenceError for a missing global goes to the tab console as
  "missing web API: <name>" so the owner's next report names it. Tests
  per global; re-run all suites + ASan. Commit "m6-pre: web globals
  baseline (navigator, location, ...)", build out/browser-m5.1.apk from
  clean, re-render the download page with label m5.1 (notes-m5.1.html),
  verify it, do not publish, then continue milestone 6.
