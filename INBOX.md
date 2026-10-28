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
- 2026-10-18 19:05 — Owner request, do it right after the m5.1 web
  globals fix and before milestone 6, as its own commits: "Also add error
  log export, measure, make sure it doesn't affect performance."
  Design: one process-lifetime ring buffer in C, preallocated once (e.g.
  256 KB, fixed-size records or length-prefixed entries; no malloc per
  entry, oldest overwritten). Entries: wall time, monotonic ms, tab id,
  page URL (truncated), kind (js-uncaught, js-console-error, missing-web-api,
  network, http-status>=400, parse-limit, native-crash, java-crash), message
  (truncated), JS file:line when known. Nothing is written to disk during
  normal use: the ring is written only on export, and on a crash (native:
  sigaction handler for SIGSEGV/SIGABRT/SIGBUS/SIGFPE writing the ring with
  write(2) only, async-signal-safe, to files/crash-<time>.log, then
  re-raising; Java: default uncaught-exception handler doing the same
  through JNI) — on the next start, offer the crash log for export.
  Export: an "Export error log" item in the console menu that writes the
  ring plus device/app info (APK SHA-256, build, Android version, model,
  locale, last 20 navigations) to a text file and opens the Android share
  sheet (a small hand-written ContentProvider; no androidx). Measure,
  don't assert, and put numbers in PROGRESS.md and NOTES.md: A/B with
  logging compiled in and enabled vs a build flag that turns logging into
  no-ops, on the host: page load time for the example.com and google
  fixtures (n>=21, medians), allocation calls per load (must be identical:
  0 extra), cost per log call (ns, n>=1e6), and cold-start time of the JNI
  test harness. A difference under the noise floor is reported as such,
  with the noise floor. Tests: ring wraparound and truncation, concurrent
  writers (JS thread + network thread), crash-handler path in a child
  process (writes a file, re-raises), export file format. Commit as
  "m5.2: error log ...", build out/browser-m5.2.apk from clean, re-render
  the download page as m5.2 (notes-m5.2.html covering m5.1 and m5.2),
  verify, do not publish, then continue milestone 6.
- 2026-10-18 19:10 — Owner's phone console from m5 is summarised in
  reports/phone-console-2026-10-18-m5.md. Extend the m5.1 web-globals work
  with, in this order, each with a red test reproducing the logged error
  first: `location` on window AND `document.location` (same object);
  `document.currentScript` (set while each classic script runs, null
  otherwise); `URL` and `URLSearchParams` (WHATWG parsing for http(s),
  searchParams live-linked, toString, iteration); `MutationObserver`
  (childList, attributes, characterData, subtree, attributeFilter,
  takeRecords, disconnect; records delivered as a microtask, page
  lifetime, records allocated in the page arena); `matchMedia` and
  `requestAnimationFrame` are already on your list (confirmed: kagi.com
  dies on exactly those two). Add `IntersectionObserver` as a minimal
  version (reports isIntersecting from layout once per frame), since
  lazy-loading code expects it. Leave `navigator.userAgentData`
  undefined. Console: `clear()` and typing `clear` clears the tab console;
  collapse consecutive identical console entries into one line with a
  "(xN)" count. After m5.1, load saved copies of google.com/search?q=hello,
  duckduckgo.com and kagi.com on the host (save them as fixtures) and list
  every remaining error in PROGRESS.md.
- 2026-10-18 19:50 — Follow-up on 29b577a (do it inside m5.2 or right
  after, not now): the web-globals prelude costs +519 us and +196 KB of
  page arena per navigation, measured. Cut it: compile the prelude to
  QuickJS bytecode once per process (JS_WriteObject at build or first
  use) and load that per page, and/or define rarely used APIs (URL,
  observers, storage) as lazy getters that build on first access. Report
  before/after with the same measurement.
- 2026-10-18 20:20 — Owner: "So hard to navigate without css." CSS jumps
  the line: after the m5.2 commit and APK (finish m5.2 first, including
  the prelude cost cut), do NOT resume milestone 6. Record queue item #30
  as blocked with the result "m5.1 + m5.2 done; m6 images parked at
  1396b49 to let CSS (#37) go first; requeue #30 after #37", then go back
  to step 1 of the worker loop (q claim): it hands you the CSS item (#37) next.
- 2026-10-18 20:27 — Owner raised the browser usage guard to 95% weekly
  (JOB-RULES.md updated). Stop at 95%, not 90%.
- 2026-10-18 21:47 — Coordinator review of reports/screens (1f3c7f9):
  wikipedia.png looks right. hackernews.png has two layout bugs to fix
  inside m7, red test first for each: (1) the header is crushed into a
  narrow column ("Hac/ker/New/s", nav links stacked) and its orange bar
  is missing — HN styles with presentational HTML attributes, so map
  them into the cascade at author-origin zero specificity: bgcolor,
  width/height on table/td/th/img, align/valign, cellpadding/cellspacing,
  border on table, <font color size face>, <center>, nowrap; (2) table
  rows as flex can't size columns: ranks wrap ("1/1.", "2/0.") because
  the rank column gets no width. Replace with a basic auto table layout:
  per-column min-content/max-content widths across all rows, distribute
  the available width, honour width attributes/CSS widths and colspan;
  rows are then laid out with those shared column widths. Re-render all
  five screenshots afterwards.
- 2026-10-18 22:25 — Review of 3bf44c2's bench: CSS made the first frame
  ~35-90x slower and the page arena much larger (wikipedia 0.77 -> 69 ms
  and +5.6 MB; duckduckgo 0.05 -> 4 ms and +947 KB with NO author sheets;
  google 0.006 -> 0.04 ms and +182 KB for 31 nodes). Arena growth with no
  author sheets suggests the UA stylesheet is parsed per page: parse it
  once per process into process-lifetime memory and share it. Then
  profile wikipedia (perf or a sampling build) and fix the top costs —
  likely candidates: rule buckets missing for descendant-heavy selectors,
  no style sharing between siblings with the same tag/class/attributes,
  recomputing inherited values per property. Target, measured: wikipedia
  style+layout under 10 ms on the host and arena growth under 1 MB. Do
  this before the m7 APK if the usage guard allows; otherwise ship the
  APK and leave this as the first item after the reset.
- 2026-10-18 22:55 — PRIORITY after your current CSS-speed commit, before
  images: owner hit Google's "unusual traffic" (sorry/CAPTCHA) page on a
  search, phone on a Turkish mobile network. Ship as m7.1, red tests first:
  (1) User-Agent: today it is "Mozilla/5.0 (Linux; Android)
  dev.meliksah.browser/0.5", which no site recognises as a browser. Use
  the Chrome-for-Android shape with the real Android version and model,
  e.g. "Mozilla/5.0 (Linux; Android <release>; <model>) AppleWebKit/537.36
  (KHTML, like Gecko) Chrome/<current stable major>.0.0.0 Mobile
  Safari/537.36", built once per process; navigator.userAgent must equal
  the header (js_web.c hard-codes it today — take it from the shell).
  (2) Send Accept-Language from the device locales (e.g. "tr-TR,tr;q=0.9,
  en-US;q=0.8,en;q=0.7") and navigator.language(s) to match; a browser-like
  Accept header for documents. (3) Cookies, handmade (RFC 6265 subset): a
  process-lifetime jar keyed by registrable domain (a small public-suffix
  list for common TLDs incl. com.tr), Set-Cookie parsing (Domain, Path,
  Expires, Max-Age, Secure, HttpOnly, SameSite; default Lax), Cookie header
  on requests, third-party cookies blocked, document.cookie read/write for
  non-HttpOnly cookies (replacing the empty stub), persisted to a
  versioned file in the session format style (atomic write on pause, CRC,
  corrupt -> start empty), a "Clear cookies" item in the URL-bar long-press
  menu. Also follow redirects manually so Set-Cookie on 3xx responses is
  kept. Tests: parsing edge cases, domain/path matching, expiry, the
  third-party rule, persistence round trip and corruption. Re-run all
  suites + ASan, build out/browser-m7.1.apk, re-render the download page
  as m7.1, verify, do not publish, then continue #30 as planned.
- 2026-10-18 23:00 — Owner phone screenshot (m7, accounts.google.com
  sign-in for Kagi): CSS works well overall. Bugs, red test first, fold
  into m7.1: (1) the page draws under the status bar — since the top bar
  was removed in m4 the page view no longer applies the top system-bar
  inset (the page's own header overlaps the clock/icons); pad the page
  viewport by WindowInsets top (and keep the bottom bar's insets). (2)
  Material outlined text field: the "Email or phone" input renders as a
  narrow box with the outline's top border broken around it — the field
  is a flex/absolute stack (notched outline: leading/notch/trailing
  divs, a floating label, the input at 100% width); the input should
  span the container width and the label sit in the notch. Save
  accounts.google.com/signin/identifier as a fixture, render it with the
  host screenshot tool and compare. (3) Inline baseline alignment: in
  "Privacy Policy and Terms of Service ." the plain words sit lower than
  the links and the period floats — inline boxes of different font
  sizes in one line must share the line's baseline.
- 2026-10-18 23:05 — Owner's exported error log (m7, Samsung SM-S721B,
  Android 16, locale en-US) is at
  reports/phone-error-log-2026-10-18-2300-m7.txt. The export works. Fold
  into m7.1, red test first each:
  (1) google.com/sorry came back as HTTP 429, and the CAPTCHA script
  (recaptcha/enterprise.js:1:994) died with "not a function" — expected
  without iframes; just confirm the 429 path shows the page and logs once.
  (2) accounts.google.com/v3/signin/identifier answered HTTP 400 on the
  first request of Kagi's "Sign in with Google" flow, then the follow-up
  URL rendered. Most likely the missing cookie jar (Google sets cookies
  on the OAuth start/redirect chain); after the jar lands, replay the
  chain on the host (save headers) and check the 400 is gone.
  (3) `Image` is missing (facebook inline 9:1:2106): add the Image(width,
  height) constructor returning an <img> element (load/error events
  async; real loading comes with images).
  (4) Kagi: HTMLDetailsElement missing. Fix the root cause the m7 worker
  named: give each element its own interface prototype chain
  (HTMLElement -> HTMLDivElement / HTMLAnchorElement / HTMLImageElement /
  HTMLInputElement / HTMLFormElement / HTMLDetailsElement / ... for the
  tags the tree builder knows, HTMLUnknownElement otherwise) so
  `instanceof HTMLDetailsElement` is true only for <details>. Render
  <details>/<summary> (closed shows only summary with a marker; tapping
  summary toggles `open` and fires 'toggle').
  (5) facebook inline 4:5:1126 "TypeError: not a function" right after
  MutationObserver now exists: save m.facebook.com as a fixture, find the
  call, add it if it's a web API.
  (6) The log records each missing global twice (js-uncaught +
  missing-web-api, and the pair repeats): one missing-web-api entry per
  name per page is enough.
  Accept-Language: this phone reports en-US, so the header must come from
  the device locales, not a hard-coded tr-TR.
- 2026-10-18 23:15 — Owner screen recording (m7, github.com, 21 s):
  contact sheet at reports/phone/github-recording-2026-10-18-2311-sheet.png
  (14 frames, 1.5 s apart). Typing in the URL bar with the Turkish
  keyboard works. Problems, as a new item after m7.1 (call it m7.2), red
  test first, using a saved github.com fixture rendered with the host
  screenshot tool and compared before/after:
  (1) about 4-5 s of blank white page after Go before anything draws: add
  a thin loading progress bar in the bottom bar and paint progressively
  (first paint after the HTML and blocking CSS arrive, not after all
  scripts); measure time-to-first-paint for the github fixture on the host.
  (2) the layout is far wider than the screen and pans sideways: the nav
  ("Platform, Solutions, Resources...") sits off to the right and the
  page scrolls horizontally. Find which boxes overflow the 412 px
  viewport (likely grid treated as block, max-width/min-width with
  percentages, or flex items not shrinking) and fix; the root should
  never be wider than the viewport unless a box truly needs it.
  (3) large solid black staircase shapes cover the content and hide text:
  GitHub's dark hero uses linear/radial-gradient backgrounds, masks,
  background images and SVG; until those are supported, an unsupported
  background-image must leave the element transparent over its
  background-color instead of drawing solid black, and color-on-dark
  text must stay visible. Identify what draws the staircase.
  (4) the green "Sign up" button stretches the full width; check flex
  item sizing against the fixture.
- 2026-10-18 23:32 — Owner clarification on milestone 8 (#38, Speedometer):
  there is no Tuesday deadline. Start it only after the weekly usage reset
  (2026-10-19 ~21:50 local); if the queue hands you #38 before then,
  release it (q release) and stop. Ignore "by the Tuesday reset" in its
  brief; the rest of the brief stands.
- 2026-10-19 00:05 — Carry the m7.1 leftovers into m7.2 (PROGRESS.md
  lines ~717-721): outlined text field, inline baseline, google 400 replay
  with the jar, facebook 4:5:1126 fixture, 429 re-check. On the status bar
  overlap: the root pads by systemBars() insets, so suspect what is drawn
  outside that padding — Google's sign-in header is position:fixed/sticky
  at top:0, and the m7 fixed layers may be drawn in window coordinates
  instead of the padded page viewport. Check how fixed layers and the
  page canvas translate/clip against the inset on the host with a fixture
  that has a fixed top:0 header and a 24 dp simulated inset; red test first.
- 2026-10-19 00:12 — Coordinator triage of the owner's latest phone console
  (m7.1: browseraudit.com, dotnet tutorial, wikipedia.org portal, kagi,
  geeksforgeeks, youtube). I fetched the failing scripts and read the code
  at each error column; five missing DOM methods explain almost every
  "not a function". Put these FIRST in m7.3 (#40), red test each:
  (a) getElementsByTagName (document and Element; live HTMLCollection is
      fine as a snapshot for now, say so) — dotnet theme-toggle.min.js 2:2877,
      lite-yt-embed 1:2502, wikipedia index js 1:20366, 1:17926, 1:19240,
      1:13743, and jQuery's ready path (jquery-custom.min.js 2:30920
      `y.getElementsByTagName("body")`). Also getElementsByClassName.
  (b) document.createDocumentFragment + DocumentFragment — jQuery's support
      check at jquery-custom.min.js 4:3656 dies on it, so jQuery never
      defines $/jQuery: that is the cause of every "$ is not defined" and
      "Bootstrap's JavaScript requires jQuery" on browseraudit and dotnet.
  (c) Element.prototype.matches and closest — wikipedia 1:674 polyfills
      closest via `Element.prototype.matches.call` (matches is undefined);
      kagi k_lan.js 1:8780, 79323, 79925 call `e.target.closest(...)`.
      (Also check event.target is the element, never a Text node.)
  (d) :has() in the selector engine — kagi k_lan.js 1:45803
      `.dropdown:has(.dd-toggle:checked)`.
  (e) document.createRange().createContextualFragment and
      Element.replaceChildren — prism.min.js 1:3083 (syntax highlighting).
  (f) crypto.getRandomValues and crypto.randomUUID — dotnet ocv-feedback.
  Then the rest of #40 as written. Fetched copies of those scripts are
  worth saving as fixtures (the worker can re-fetch).
- 2026-10-19 00:40 — Owner is on a plane until about the reset and wants
  the remaining weekly usage used: the browser guard is now 99% weekly
  (JOB-RULES.md). Commit after every green step so a stop at the limit
  loses nothing, keep PROGRESS.md resumable, and work #39 then #40 (#40's
  00:12 triage list first). Speedometer (#38) still waits for the reset.
- 2026-10-19 17:45 — Another owner console paste (from a pre-m7.2 build:
  it still shows the old selector error and missing getElementsByTagName,
  which m7.2 fixed). New items for #40 after the 00:12 list:
  (1) marginalia-search.com: `fetch is not defined` (typeahead.js:27,
      already in #40) and language-button.js:4:10 `addEventListener of
      null` on every search page — check whether getElementById misses an
      element that exists (script position/defer, or id lookup on elements
      created later) with a saved fixture.
  (2) html.duckduckgo.com/html/?q=sa redirected the tab to
      duckduckgo.com/anomaly.js?... (DDG's bot check) and the tab navigated
      to a .js URL as if it were a page: find what triggered that
      navigation (meta refresh, form, location assignment) and make sure a
      script resource is never loaded as the top-level document by
      accident; note what DDG's check wants.
  (3) github.com/signup?source=form-home-signup returned HTTP 403 when
      submitted from the home page form: replay it with the jar and the
      new headers and see what GitHub rejects (Origin/Referer on form
      GET? Sec-Fetch-Site?).
  (4) google.com home (no 429 this time) inline scripts: `'load' of
      undefined` (1:1:241), `not a function` (3:18:1510), `'ved' of
      undefined` (5:2:74), `invalid 'in' operand` (6:1:132) — identify with
      a fixture once the 00:12 list lands.
  (5) Console: the owner typed `ls`, `cookies`, `reload`, `clear` as
      commands. Add a few console commands that don't shadow page globals
      (only when the name is not defined on the page): help, clear, reload,
      cookies (this site's cookies, values truncated), errors (this page's
      error log entries), ls (the page's global names added by scripts).
- 2026-10-19 19:00 — Owner: "finish the tokens, it resets in 2 hrs anyway".
  Speedometer (#38) may start NOW (this replaces the 23:32 "wait for the
  reset" entry). Guard is 100% weekly. Do Phase 1 first (gap report) and
  commit it as soon as it is written; commit after every step, since the
  limit can stop you at any moment. Phase 2/3 continue after the reset.
- 2026-10-19 22:08 — Weekly usage reset. Guard back to 95% (the 99/100% raise was for the old week only). #38 requeued: modules (G1) next.

## 2026-10-20 16:10 coordinator
Four JVM crashes today in the WPT runner, same stack every time (hs_err_pid1413317/1510483/1594971/2123825.log in the repo root, 06:44-15:55):
SIGSEGV in js_free_value_rt+0x3a <- js_create_module_function+0x194 <- js_create_module_function+0x1d0 (recursing).
Not recorded in NOTES/PROGRESS. Don't fix it inside m11: name it in wpt-m11.md as a known crash (which test, if the runner log shows it) and move the hs_err files out of the repo root into logs/. It is queued as its own bug item.

## 2026-10-21 coordinator
Release numbering from now on follows build order: the next APK anyone builds is m13, the one after m14, whatever milestone produced it (owner was confused that m12-timing was older than m11.1). Measurement variants keep the same number with a suffix (m13-timing).
Owner said "keep on working".

## 2026-10-22 owner (via coordinator)
Direction: the core must be self-contained C. Java stays only as the Android skin (platform requirement). Next: move page-load orchestration from Java into C (#67), then a Windows exe as a thin, handmade-style Win32 skin (#68): plain Win32 API, no frameworks, no runtimes, our own code where reasonable; OS services only for what is unreasonable to ship (TLS, font fallback).

## 2026-10-22 coordinator: parallel lanes
Owner asked to parallelize. Lanes now: browser (this tree: #66, #67, #68), browser-review (#69, read-only bug hunt, writes only ~/projects/browser-review/), browser-raster (#70, worktree ~/projects/browser-wt/raster, branch raster: C software renderer for the Windows skin), browser-fix (worktree ~/projects/browser-wt/fix, branch fix: fixes for #69's findings, queued when #69 reports). #68 builds on raster.c once the coordinator merges branch raster into main. The VM has 2 cores: benches are noisier while lanes run in parallel; re-measure the A/A noise floor under current load in every A/B and say so.
- 2026-10-22 12:45 coordinator: lane browser-mac added (#71, worktree ~/projects/browser-wt/mac, branch mac): macOS toolchain spike, then a thin handmade macOS skin after #67/#70.
- 2026-10-22 13:42 coordinator: #70 (raster.c) is done on branch `raster`, #71 (macOS probe) on branch `mac`. Not merged yet because #67 is mid-work in this tree. Whoever starts #68 (Windows skin): first check `git branch --merged main`; if `raster` and `mac` are not in it, merge them (`git merge --no-ff raster`, then `mac`), resolve PROGRESS.md/NOTES.md append conflicts by keeping both sides, run the host suites, commit, then start #68.
- 2026-10-22 13:50 coordinator: new skill ~/.claude/skills/ab-measure/SKILL.md. Every speed claim or speed gate from now on follows it (A, B, A2 rotation; noise floor beside every number; "within noise" is a failed "faster" gate; numbers into NOTES.md with the decision).
- 2026-10-22 16:12 coordinator: m20 was published (sha256 31d34e57...) and then rebuilt under the same name (f6d4997) with F14 + the macOS check. Never reuse a number once an APK has been built: a rebuild is the next number (that one should have been m21, versionCode 30). The published m20 stays the published m20; the next APK anyone builds is m21.
- 2026-10-23 16:00 coordinator: two new skills. ~/.claude/skills/fix-findings/SKILL.md for fixing proven findings (red test, local fix, full suites + sanitizers before each commit, one commit per finding). ~/.claude/skills/browser-release/SKILL.md for every item's release tail (suites -> gates -> next-numbered APK/exe -> verified page, never published). Briefs will point to them instead of repeating the steps.
- 2026-10-23 21:40 owner: usage guard lowered to 85 % weekly all-models (JOB-RULES.md updated). Workers check it at item start AND again before starting each long step (WPT runs, builds); at or above 85 %, finish the current commit, record it in PROGRESS.md and block the item.
- 2026-10-24 01:15 coordinator: Xvfb :99 is shared and was caught by two workers at once (#94's text_widths screenshot captured #93's window). Each worker runs its own private display (Xvfb :1NN with NN from its worker id or item number) and passes DISPLAY explicitly; scripts/run-linux-xvfb.sh and the linux_smoke suite should pick a free display themselves (#97: make that the default if it is not already).
- 2026-10-24 11:16 owner (via the peer session): redroid stays STOPPED when idle. Whoever starts it stops it inside the same hold of ~/.claude/locks/device.lock (`exec 8>~/.claude/locks/device.lock; flock -w 1800 8; ...; timeout 90 ~/tools/redroid-lxc/redroid stop; sudo -n lxc-info -n redroid -s` -> `State: STOPPED`, said in PROGRESS). Host tests and static APK checks first, as before. JOB-RULES.md has it. Also: the VM has 2 vCPUs; the queue now runs at most 2 workers, so expect slow suites and split long runs under the 30 min background limit.
- 2026-10-24 14:15 owner: no builds for a while (no APK, exe or Linux binary, no download pages) until the coordinator says so. Gates (suites, sanitizers, A/B) still run as usual. Measured for reference: an APK build took ~2 min (m49), an exe ~1 min (m53); the release gates took ~50 min (#116: host suites ~19 min, ASan ~28 min, on 2 vCPUs).
- 2026-10-24 17:10 owner: 'finish this up even if it exceeds 85': the 85 % weekly guard is lifted for #123 (the timer fix) and #121 (the release: merges, gates, APK m55, exe m56, Linux m57) ONLY. Every other item keeps the guard and stays held until the weekly reset. Still record the usage figure at each long step.
- 2026-10-28 owner (via #130): "change to hash instead of m numbers". Artifacts are named by the first 12 hex
  digits of their own sha256: out/browser-<hash12>.apk, out/browser-<hash12>.exe, out/browser-<hash12>-linux, pages
  and notes labelled the same way. This replaces the 2026-10-21 and 2026-10-22 16:12 numbering rules: nobody picks a
  number any more, the scripts hash and rename after the build (scripts/build.sh, scripts/build-windows.sh release,
  scripts/build-linux.sh release). The only counter left is the APK's VERSION_CODE in scripts/build.sh, bumped by one
  for every APK handed over. Steps: ~/.claude/skills/browser-release/SKILL.md Phase 3.
- 2026-10-28 owner (via #131): "no i meant git hash". Release files are named by the 12-char commit they were built
  from (`git rev-parse --short=12 HEAD`): out/browser-<commit12>.apk, .exe and -linux, one name for every file of a
  release. This replaces the #130 entry above (sha256 names). A release build refuses a tree whose src, vendor or
  scripts differ from HEAD, so commit (VERSION_CODE bump included) before building. VERSION_CODE in scripts/build.sh
  stays the APK counter. Pages show the commit with the file's sha256 beside it; verify-download-page.py checks that
  sha256. Steps: ~/.claude/skills/browser-release/SKILL.md Phase 3.
