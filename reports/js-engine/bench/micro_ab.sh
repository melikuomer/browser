#!/usr/bin/env bash
# A/B of micro.js rows between a saved quickjs.c (A) and the tree's (B): two qjs_bench builds
# (-O2, the APK's defines, host clang), rows run alternately, one process per row per side
# per round. Prints one line per run and the min of warm_us per side.
#   reports/js-engine/bench/micro_ab.sh <A quickjs.c> <rounds> <row>...
set -euo pipefail
source "$HOME/tools/env.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
A_SOURCE=$1
ROUNDS=$2
shift 2
BUILD=$ROOT/out/micro-ab
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
for side in A B; do
    rm -rf "$BUILD/$side"
    mkdir -p "$BUILD/$side"
    cp -r "$ROOT/vendor/quickjs-ng" "$BUILD/$side/qjs"
    [ "$side" = A ] && cp "$A_SOURCE" "$BUILD/$side/qjs/quickjs.c"
    for name in quickjs libregexp libunicode dtoa; do
        timeout 600 cc -O2 $DEFINES -w -c "$BUILD/$side/qjs/$name.c" -o "$BUILD/$side/$name.o"
    done
    timeout 600 cc -O2 $DEFINES -I"$BUILD/$side/qjs" "$HERE/qjs_bench.c" "$BUILD/$side"/*.o -lm -lpthread -o "$BUILD/$side/qjs_bench"
done
for row in "$@"; do
    { echo "var ENGINE = \"ab\"; var ONLY = \"$row\";"; cat "$HERE/micro.js"; } > "$BUILD/$row.js"
    for round in $(seq 1 "$ROUNDS"); do
        for side in A B; do
            echo "RESULT $side $(timeout 600 "$BUILD/$side/qjs_bench" run "$BUILD/$row.js")"
        done
    done
done | tee "$BUILD/last.txt"
python3 - "$BUILD/last.txt" <<'PY'
import json, sys, collections
best = collections.defaultdict(lambda: float("inf"))
for line in open(sys.argv[1]):
    side, payload = line.split(" ", 2)[1:]
    row = json.loads(payload)
    best[(row["name"], side)] = min(best[(row["name"], side)], row["warm_us"])
for name in sorted({name for name, _ in best}):
    a, b = best[(name, "A")], best[(name, "B")]
    print(f"{name}: A {a:.4f} us  B {b:.4f} us  B/A {b / a:.3f}")
PY
