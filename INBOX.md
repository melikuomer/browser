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
