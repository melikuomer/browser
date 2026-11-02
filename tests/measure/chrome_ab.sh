#!/usr/bin/env bash
# #105: chrome_build per paint, A (the base commit's src/c) vs B (this tree's), A2 = A again
# (the noise floor), rotating per round, with the shipped Linux compiler (env.sh's cc, -O2).
# Raw "RUN <side> <round> ..." lines to stdout; tests/measure/chrome_ab.py gives the verdict.
#   tests/measure/chrome_ab.sh <base commit> [rounds, default 15]
#   B_FLAGS=-DBENCH_LAYOUT_SENT ...   B holds the layout instead of recomputing it per paint
#   A_FLAGS=-DBENCH_LAYOUT ...        a base that has #105 step B's API already (#106 measured so)
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE=$1
ROUNDS=${2:-15}
BUILD=$ROOT/out/chrome-ab
rm -rf "$BUILD/base" && mkdir -p "$BUILD/base"
git -C "$ROOT" archive "$BASE" src/c | tar -x -C "$BUILD/base"
# Only chrome.c (and its header) differs between the sides; the rest of the core it measures text
# with is this tree's, which the base has the same (and the archive has no vendor/ for image.c).
CORE="arena html_tokenizer html_tree dom layout selector form image css style text_select"
SOURCES=$(for name in $CORE; do echo "$ROOT/src/c/$name.c"; done)
timeout 600 cc -O2 -funsigned-char -D_GNU_SOURCE ${A_FLAGS:-} -I"$BUILD/base/src/c" -I"$ROOT/src/c" "$ROOT/tests/measure/chrome_build_bench.c" \
    "$BUILD/base/src/c/chrome.c" $SOURCES -lm -o "$BUILD/bench_a"
timeout 600 cc -O2 -funsigned-char -D_GNU_SOURCE -DBENCH_LAYOUT ${B_FLAGS:-} -I"$ROOT/src/c" "$ROOT/tests/measure/chrome_build_bench.c" \
    "$ROOT/src/c/chrome.c" $SOURCES -lm -o "$BUILD/bench_b"
echo "(cc: $(cc --version 2>&1 | head -1)); A_FLAGS ${A_FLAGS:-none}; B_FLAGS ${B_FLAGS:-none}; base $(git -C "$ROOT" rev-parse --short "$BASE"), new $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet -- src/c || echo +dirty); $ROUNDS rounds; load $(cut -d' ' -f1-3 /proc/loadavg)"
for round in $(seq "$ROUNDS"); do
    for side in a b a2; do
        binary=$BUILD/bench_${side%2}
        echo "RUN $side $round $("$binary")"
    done
done
