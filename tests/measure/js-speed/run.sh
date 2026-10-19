#!/usr/bin/env bash
# Same JavaScript under the vendored QuickJS-ng (built -O2 like the APK) and
# under node (V8, JIT tiers on) on this host, rounds alternating so drift hits
# both. Prints one JSON line per benchmark per round per engine, then a table
# of medians and the QuickJS/V8 ratio.
#   tests/measure/js-speed/run.sh [rounds, default 5]
# Needs the Speedometer mirror (scripts/fetch-speedometer.sh) for the TodoMVC
# ES5 sources and translations.
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
HERE=$ROOT/tests/measure/js-speed
BUILD=$ROOT/out/host/js-speed
QJS=$ROOT/vendor/quickjs-ng
ES5=$ROOT/tests/fixtures/speedometer/resources/todomvc/vanilla-examples/javascript-es5/dist
rounds=${1:-5}
mkdir -p "$BUILD"

DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 cc -O2 $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
timeout 600 cc -O2 $DEFINES -Wall -Wextra -I"$QJS" "$HERE/qjs_run.c" "$BUILD/quickjs.o" "$BUILD/libregexp.o" \
    "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/qjs_run"

body="$BUILD/body.js"
{
    cat "$HERE/harness.js"
    sed 's/^export const todos =/globalThis.todos =/; s/^export const /globalThis./' "$ROOT/tests/fixtures/speedometer/resources/translations.mjs"
    cat "$HERE/fake_dom.js"
    for file in helpers store model template view controller; do
        cat "$ES5/$file.js"
    done
    cat "$HERE/todomvc_es5.js"
    for file in richards deltablue navier-stokes splay raytrace; do
        cat "$HERE/octane/$file.js"
    done
} > "$body"
{ echo 'var ENGINE = "quickjs";'; cat "$body"; echo 'runAll(ENGINE);'; } > "$BUILD/quickjs.js"
{ echo 'var print = console.log; var now = function () { return performance.now(); }; var ENGINE = "v8";'; cat "$body"; echo 'runAll(ENGINE);'; } > "$BUILD/v8.js"

echo "host: $(uname -m), $(nproc) cores, cc $(cc -dumpfullversion 2>/dev/null || cc -dumpversion), node $(node --version)"
results="$BUILD/results.jsonl"
: > "$results"
for round in $(seq 1 "$rounds"); do
    timeout 900 "$BUILD/qjs_run" "$BUILD/quickjs.js" | tee -a "$results"
    timeout 900 node "$BUILD/v8.js" | tee -a "$results"
done

python3 -I - "$results" <<'EOF'
import json, statistics, sys
rows = [json.loads(line) for line in open(sys.argv[1]) if line.startswith("{")]
names = []
for row in rows:
    if row["name"] not in names:
        names.append(row["name"])
print()
print("| benchmark | QuickJS ms/run (median of rounds, min-max) | V8 ms/run | QuickJS / V8 |")
print("|---|---:|---:|---:|")
ratios = []
for name in names:
    quick = [row["median_ms"] for row in rows if row["name"] == name and row["engine"] == "quickjs"]
    v8 = [row["median_ms"] for row in rows if row["name"] == name and row["engine"] == "v8"]
    ratio = statistics.median(quick) / statistics.median(v8)
    ratios.append(ratio)
    print("| %s | %.3f (%.3f-%.3f, n=%d) | %.4f (%.4f-%.4f, n=%d) | %.1f |" % (name, statistics.median(quick), min(quick), max(quick), len(quick),
          statistics.median(v8), min(v8), max(v8), len(v8), ratio))
print("| geomean of ratios | | | %.1f |" % statistics.geometric_mean(ratios))
EOF
