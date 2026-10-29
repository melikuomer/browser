#!/usr/bin/env bash
# Resize A/B (#128): tests/measure/resize_bench.c (this tree's copy) built with the shipped
# compiler (clang, -O2) against the base tree's src/c and against this tree's, then per round
# three processes in rotating order: base, new, base again (A/A, the noise floor). Each process
# runs one sweep (60 width steps) per site. Raw SWEEP lines prefixed "RUN <side>";
# tests/measure/resize_ab.py gives the verdict.
#   tests/measure/resize_ab.sh <base tree dir> [rounds, default 15] [sites]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE=$(cd "$1" && pwd)
ROUNDS=${2:-15}
SITES=${3:-hackernews kagi marginalia wikipedia wikipedia-desktop}
BUILD=$ROOT/out/resize-ab
mkdir -p "$BUILD"
source "$HOME/tools/env.sh"
CC=${HOST_CC:-clang}
CORE="arena html_tokenizer html_tree dom layout selector form image css style raster"
for side in base new; do
    tree=$ROOT
    [ $side = base ] && tree=$BASE
    SOURCES=$(for name in $CORE; do echo "$tree/src/c/$name.c"; done)
    timeout 600 $CC -O2 -g -funsigned-char -I"$tree/src/c" "$ROOT/tests/measure/resize_bench.c" $SOURCES -lm -o "$BUILD/resize_bench_$side"
done
echo "(cc: $($CC --version | head -1)); base $(git -C "$BASE" rev-parse --short HEAD), new $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet -- src/c || echo +dirty); 1 sweep per process; $ROUNDS rounds; load $(cut -d' ' -f1-3 /proc/loadavg)"
run() {
    timeout 600 "$BUILD/resize_bench_$1" "$ROOT/tests/fixtures/sites" 1 $SITES | grep '^SWEEP' | sed "s/^/RUN $2 /"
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
