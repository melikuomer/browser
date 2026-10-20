#!/usr/bin/env bash
# Interpreter-vs-JIT micro-benchmarks and the compile/bytecode-cache benchmark.
#   reports/js-engine/bench/run.sh micro [rounds=3]
#   reports/js-engine/bench/run.sh compile [n=10]
#   QJS_CC=gcc reports/js-engine/bench/run.sh qjs [rounds=3]   (QuickJS only, one build)
# QuickJS is built privately in /tmp from vendor/quickjs-ng (the vendored files are read,
# never written), -O2 with the APK's defines. V8 is the host's node in four configurations:
# default (all tiers), --jitless (Ignition only), --max-lazy, and Sparkplug-only
# (--no-maglev --no-turbofan: the non-optimizing baseline compiler, no speculation).
# Results are JSON lines in $BUILD/*.jsonl; summarize.py prints the tables.
set -euo pipefail
source "$HOME/tools/env.sh"
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../../.." && pwd)
QJS=$ROOT/vendor/quickjs-ng
# QJS_CC picks the compiler for QuickJS (default: cc on PATH, which after env.sh is
# ~/tools/bin/cc = clang 22; the APK uses the NDK's clang). One build directory per compiler.
QJS_CC=${QJS_CC:-cc}
BUILD=/tmp/w-cbd18a-qjs-$(basename "$QJS_CC")
mkdir -p "$BUILD"

DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 "$QJS_CC" -O2 $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
timeout 600 "$QJS_CC" -O2 $DEFINES -Wall -Wextra -I"$QJS" "$HERE/qjs_bench.c" "$BUILD/quickjs.o" "$BUILD/libregexp.o" \
    "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/qjs_bench"

echo "host: $(uname -m), $(nproc) cores, load $(cut -d' ' -f1-3 /proc/loadavg), QuickJS cc $("$QJS_CC" --version 2>&1 | head -1), node $(node --version)"

case "${1:-micro}" in
micro)
    rounds=${2:-3}
    { echo "var ENGINE = \"${QJS_ENGINE_NAME:-quickjs}\";"; cat "$HERE/micro.js"; } > "$BUILD/micro-qjs.js"
    shim='var print = console.log; var now = function () { return performance.now(); };'
    out=$BUILD/micro.jsonl
    : > "$out"
    for round in $(seq 1 "$rounds"); do
        timeout 900 "$BUILD/qjs_bench" run "$BUILD/micro-qjs.js" | tee -a "$out"
        for mode in v8 v8-jitless v8-sparkplug v8-max-lazy; do
            case $mode in
                v8) flags= ;;
                v8-jitless) flags=--jitless ;;
                v8-sparkplug) flags="--no-maglev --no-turbofan" ;;
                v8-max-lazy) flags=--max-lazy ;;
            esac
            { echo "$shim var ENGINE = \"$mode\";"; cat "$HERE/micro.js"; } > "$BUILD/micro-$mode.js"
            timeout 900 node $flags "$BUILD/micro-$mode.js" | tee -a "$out"
        done
    done
    python3 -I "$HERE/summarize.py" micro "$out"
    ;;
qjs)
    # QuickJS only, for comparing builds (QJS_CC=gcc vs clang): JSON lines on stdout.
    rounds=${2:-3}
    { echo "var ENGINE = \"quickjs-$(basename "$QJS_CC")\";"; cat "$HERE/micro.js"; } > "$BUILD/micro-qjs-only.js"
    for round in $(seq 1 "$rounds"); do
        timeout 900 "$BUILD/qjs_bench" run "$BUILD/micro-qjs-only.js"
    done
    ;;
compile)
    count=${2:-10}
    FIX=$ROOT/tests/fixtures/speedometer/resources
    out=$BUILD/compile.jsonl
    : > "$out"
    for file in \
        todomvc/architecture-examples/react-redux/dist/app.bundle.js \
        todomvc/architecture-examples/angular-complex/dist/main.db97198c6e808d8a.js \
        charts/dist/assets/chartjs-7fd89fd7.js \
        newssite/news-nuxt/dist/_nuxt/entry.30f4d106.js \
        editors/dist/assets/tiptap-95a40ba8.js \
        editors/dist/assets/codemirror-521de7ab.js; do
        timeout 600 "$BUILD/qjs_bench" compile "$FIX/$file" "$count" | sed 's/^{/{"engine":"quickjs",/' | tee -a "$out"
        timeout 600 node --experimental-vm-modules "$HERE/node_compile.js" "$FIX/$file" "$count" 2>/dev/null | tee -a "$out"
        timeout 600 node --experimental-vm-modules --jitless "$HERE/node_compile.js" "$FIX/$file" "$count" 2>/dev/null | tee -a "$out"
        timeout 120 node --experimental-vm-modules "$HERE/node_compile.js" "$FIX/$file" 1 --produce "$BUILD/cache.bin" 2>/dev/null
        for attempt in $(seq 1 5); do
            timeout 120 node --experimental-vm-modules "$HERE/node_compile.js" "$FIX/$file" 1 --consume "$BUILD/cache.bin" 2>/dev/null \
                | sed 's/^{/{"engine":"v8-code-cache",/' | tee -a "$out"
        done
    done
    python3 -I "$HERE/summarize.py" compile "$out"
    ;;
*)
    echo "usage: run.sh micro [rounds] | run.sh compile [n]" >&2
    exit 2
    ;;
esac
