#!/usr/bin/env bash
# Layout A/B against an older tree (#66): tests/measure/style_bench.c (this tree's copy) built
# at -O2 against the base tree's src/c and against this tree's, then per round three runs
# in rotating order: base, new, and base again (A/A, the noise floor). Each run is one
# style_bench process of RUNS first frames per site and prints per-site medians; a round
# contributes one median per side. Raw "RUN" lines; tests/measure/layout_ab.py gives the verdict.
#   tests/measure/layout_ab.sh <base tree dir> [rounds, default 15] [sites, default "hackernews wikipedia kagi"]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE=$(cd "$1" && pwd)
ROUNDS=${2:-15}
SITES=${3:-hackernews wikipedia kagi}
RUNS=${RUNS:-21}
BUILD=$ROOT/out/layout-ab
mkdir -p "$BUILD"
CC=${HOST_CC:-/usr/bin/gcc}
CORE="arena html_tokenizer html_tree dom layout selector form image css style"
for side in base new; do
    tree=$ROOT
    [ $side = base ] && tree=$BASE
    SOURCES=$(for name in $CORE; do echo "$tree/src/c/$name.c"; done)
    timeout 600 $CC -O2 -g -funsigned-char -I"$tree/src/c" "$ROOT/tests/measure/style_bench.c" $SOURCES -lm -ldl -rdynamic -o "$BUILD/style_bench_$side"
done
echo "(cc: $($CC --version | head -1)); base $(git -C "$BASE" rev-parse --short HEAD), new $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet -- src/c || echo +dirty); $RUNS runs per process; $ROUNDS rounds; load $(cut -d' ' -f1-3 /proc/loadavg)"
run() {
    timeout 600 "$BUILD/style_bench_$1" "$ROOT/tests/fixtures/sites" "$RUNS" $SITES | grep -v '^(' | sed "s/^/RUN $2 /"
}
for round in $(seq 1 "$ROUNDS"); do
    case $(( round % 3 )) in
    1) order="base new base2" ;;
    2) order="new base2 base" ;;
    *) order="base2 base new" ;;
    esac
    for side in $order; do
        case $side in
        base2) run base base2 ;;
        *) run "$side" "$side" ;;
        esac
    done
done
echo "load $(cut -d' ' -f1-3 /proc/loadavg)"
