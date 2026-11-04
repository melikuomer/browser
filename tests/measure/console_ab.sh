#!/usr/bin/env bash
# console A/B (#162): tests/measure/console_bench.c built twice, -O2, against the base revision's
# src/c + src/js and against this tree's (the change spans both: the Formatter moved from the
# prelude into js_seam.c); the same QuickJS objects on both sides. Per round in rotating order:
# base, new, base again (A/A, the noise floor). Raw "RUN" lines; tests/measure/console_ab.py
# gives the verdict.
#   tests/measure/console_ab.sh <base revision> [rounds, default 15] [calls per run, default 10000]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE_REVISION=$1
ROUNDS=${2:-15}
COUNT=${3:-10000}
RUNS=${RUNS:-7}
source "$HOME/tools/env.sh"
BUILD=$ROOT/out/console-ab
QJS=$ROOT/vendor/quickjs-ng
CC=${HOST_CC:-cc}
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
rm -rf "$BUILD"
mkdir -p "$BUILD/qjs"
for name in quickjs libregexp libunicode dtoa; do
    timeout 900 $CC -O2 $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/qjs/$name.o"
done
for side in base new; do
    mkdir -p "$BUILD/$side/tests/fixtures" "$BUILD/$side/src"
    cp "$ROOT/tests/fixtures/example.com.html" "$BUILD/$side/tests/fixtures/"
done
git -C "$ROOT" archive "$BASE_REVISION" src/js src/c | tar -x -C "$BUILD/base"
cp -r "$ROOT/src/js" "$ROOT/src/c" "$BUILD/new/src/"
# The harness (tests/js_test_util.h) formats the console before reading it; the base has no
# such call, and there is nothing to format there (it formats at the call).
printf '#include "js_seam.h"\nstatic inline unsigned js_tab_console_format(JsTab *tab) { (void)tab; return 0; }\n' > "$BUILD/base_shim.h"
for side in base new; do
    C=$BUILD/$side/src/c
    SHIM=""
    # Only a base from before #162 lacks it; a later base (#167 measured against #162) has its own.
    if [ "$side" = base ] && ! grep -q js_tab_console_format "$C/js_seam.h"; then
        SHIM="-include $BUILD/base_shim.h"
    fi
    SOURCES=""
    for name in js_seam js_dom js_web js_worker webcrypto error_log cookie script_cache media media_mp4 media_webm media_player media_fake arena \
                html_tokenizer html_tree dom layout selector form image css style text_select; do
        SOURCES="$SOURCES $C/$name.c"
    done
    timeout 900 $CC -O2 $DEFINES $SHIM -I"$QJS" -I"$C" -I"$ROOT/tests" "$ROOT/tests/measure/console_bench.c" $SOURCES \
        "$BUILD"/qjs/*.o -lm -lpthread -o "$BUILD/$side/console_bench"
done
echo "(cc: $($CC --version | head -1), -O2); base $(git -C "$ROOT" rev-parse --short "$BASE_REVISION"), new $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet HEAD -- src || echo +dirty); $COUNT calls; $RUNS runs per process; $ROUNDS rounds; load $(cut -d' ' -f1-3 /proc/loadavg)"
run() {
    timeout 600 "$BUILD/$1/console_bench" "$BUILD/$1/tests/fixtures" "$COUNT" "$RUNS" | sed "s/^/RUN $2 /"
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
