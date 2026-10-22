#!/usr/bin/env bash
# Time to first paint, before (serial, the given git revision's Page/PageScripts) and after
# (progressive, the working tree), live against a URL and offline from a saved fixture.
# Runs alternate between the two so network drift hits both alike.
#   tests/measure/first_paint.sh <old revision> [runs] [url] [fixture name]
set -euo pipefail
# m18-only tool (#67 moved page-load orchestration from Java into C; the Java classes it compiles
# are gone). Run it from a checkout of ab1cfa3 (m18): git worktree add /tmp/m18 ab1cfa3.
if [ ! -f "$(cd "$(dirname "$0")/../.." && pwd)/src/java/dev/meliksah/browser/Page.java" ]; then
    echo "$(basename "$0"): m18-only tool; run it from a checkout of ab1cfa3 (see the comment at its top)" >&2
    exit 2
fi
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source "$HOME/tools/env.sh"
OLD=$1
RUNS=${2:-9}
URL=${3:-https://github.com/}
FIXTURE=${4:-github}
BUILD=$ROOT/out/measure/first-paint
rm -rf "$BUILD"
mkdir -p "$BUILD/old-src" "$BUILD/old" "$BUILD/new"
J=dev/meliksah/browser
SOURCES="JsEngine.java Page.java Dom.java DisplayList.java PageScripts.java Session.java PageStore.java"
for name in $SOURCES; do
    git -C "$ROOT" show "$OLD:src/java/$J/$name" > "$BUILD/old-src/$name"
done
(cd "$BUILD/old-src" && timeout 300 javac -encoding UTF-8 -d "$BUILD/old" $SOURCES "$ROOT/tests/measure/FirstPaintBench.java")
(cd "$ROOT/src/java/$J" && timeout 300 javac -encoding UTF-8 -d "$BUILD/new" $SOURCES "$ROOT/tests/measure/FirstPaintBench.java")
# This VM's resolver spends ~5 s on every AAAA lookup (curl: dns 5.13 s, -4: 0.06 s), which
# would swamp every cold run; IPv4 only removes that host artifact from both sides alike.
run() {
    timeout 900 java -Djava.net.preferIPv4Stack=true -Djava.library.path="$ROOT/out/host" -cp "$BUILD/$1" dev.meliksah.browser.FirstPaintBench "$ROOT/src/js" "${@:2}"
}
echo "== live $URL: 3 JVMs per side, alternating (old serial / new progressive), $RUNS runs per JVM"
for round in 1 2 3; do
    run old live serial "$RUNS" "$URL" | grep -E "cold|warm" | sed "s/^/old /"
    run new live progressive "$RUNS" "$URL" | grep -E "cold|warm" | sed "s/^/new /"
done
echo "== offline fixture $FIXTURE (CPU only: parse + cascade + layout), warm median of 21 after a cold run"
run old offline serial 22 "$ROOT/tests/fixtures/sites" "$FIXTURE" "$URL" | tail -1
run new offline progressive 22 "$ROOT/tests/fixtures/sites" "$FIXTURE" "$URL" | tail -1
