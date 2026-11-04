# Rules for queue jobs on the browser project

Every queue job on `~/projects/browser` follows these. They exist because
this VM (2 cores, 4 GB) also runs daily-learn jobs and a shared redroid
device at the same time.

- **No Gradle.** The build is `scripts/build.sh`: NDK clang for the C core
  and QuickJS, `javac` + `d8` for the Java shell, `aapt2` + `zipalign` +
  `apksigner` for the APK. Gradle keeps a ~1.1 GB daemon alive; this VM
  cannot hold two. Tools: `source ~/tools/env.sh`, SDK in
  `~/tools/android-sdk` (build-tools 36.0.0, platform android-36, NDK
  30.0.16248370), JDK in `~/tools/jdk`.
- **Test the C core on the host first.** The HTML tokenizer, tree builder,
  layout and JS bindings compile for x86_64 Linux too (`cc`/zig in
  `~/tools/bin`) and have host tests in `tests/`.
- **No emulator unless needed (owner, 2026-10-18).** Verify with host
  tests and static APK checks: `apksigner verify`, `zipalign -c -P 16 4`,
  `aapt2 dump badging`, `llvm-readelf` on each ABI's .so. The owner tests
  on their phone. If something truly can't be checked without a device,
  mark the item blocked with the reason instead of running redroid.
- **If the device is used anyway, it is shared.** Anything that touches redroid (adb install,
  am start, screencap, stopping/starting it) runs under
  `flock -w 1800 ~/.claude/locks/device.lock <command>`. How redroid and
  adb are used here: read `~/tools/redroid-lxc/setup.sh` and
  `~/projects/daily-learn/scripts/` (read only — never edit daily-learn).
  Pipe `sudo lxc-attach` output, never let it write files directly.
- **redroid stays STOPPED when idle (owner, 2026-10-24).** Whoever starts it
  stops it, inside the same lock, so it is never stopped under someone else:
  `exec 8>~/.claude/locks/device.lock; flock -w 1800 8; ...start, use...;
  timeout 90 ~/tools/redroid-lxc/redroid stop; sudo -n lxc-info -n redroid -s`
  (must print `State: STOPPED`; say so in PROGRESS). It was found running with
  nobody holding the lock, using ~290 MB of this 4 GB VM.
- **Timeouts on every step** (`timeout 600` for builds, `timeout 120` for
  device steps). Nothing long runs in the foreground without one.
- **Stop processes by PID, never by pattern (owner, 2026-11-04).** No
  `pkill -f`, `pgrep -f | xargs kill` or `killall`: the pattern is also in
  the running shell's own command line, and workers here killed their own
  shells that way several times. Keep the PID when you start something
  (`$!`), or find a server's with `ss -ltnp 'sport = :<port>'` (`fuser` is
  not installed), then `kill <pid>` and check it is gone. Stop only what you
  started.
- **Read `INBOX.md`** at the start and at every checkpoint below. Its
  entries are the owner's latest word and override the brief and these
  rules.
- **Every build and test step logs to a file:** `<command> 2>&1 | tee
  logs/$(date +%H%M%S)-<step>.log` (keep the exit status with
  `set -o pipefail`), and the PROGRESS.md line for that step links the log.
- **Checkpoint to disk as you go**, not at the end: append to
  `PROGRESS.md` after the vendoring, after each component compiles, after
  each test run (raw pass/fail/skip counts), after the APK builds, after
  the smoke check. Paths and `file:line`, not prose. A successor job must
  be able to resume from `PROGRESS.md` alone.
- **Code style:** `~/.claude/CLAUDE.md` "Code style" and "Comment / README
  style". Data-oriented C, plain structs and functions, full-word names,
  one statement per line, comments say why. State grouped by lifetime
  (process / tab / page load / frame), one owner each — see NOTES.md.
- **Commit locally after every green step** (owner, 2026-10-18): the repo
  is local only — never add a remote, never push, nothing published. Commit
  when a component compiles and its tests pass, and at each milestone end.
  Subject: `m<N>: <what landed>`; body: test counts and log paths; end with
  the `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>` line. A
  post-commit hook appends each commit to `reports/feed.log`, which is how
  the owner gets progress reports. Never commit a red tree. Before replacing
  a working file wholesale, copy the old one to `snapshots/`.
- **Usage guard:** run `claude-usage` at the start. If the weekly
  all-models figure is at or above 85%, record that in `PROGRESS.md`,
  stop, and mark the item blocked.
- Do not spawn agents or workflows.
