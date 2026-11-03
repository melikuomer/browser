#!/usr/bin/env bash
# Prelude A/B (#74): what a change to src/js costs every page. One prelude_bench binary
# (tests/measure/prelude_bench.c, -O2; the C is the same on both sides) run against the base
# revision's src/js and against this tree's, per round in rotating order: base, new, base
# again (A/A, the noise floor). prelude_bench finds the prelude at <fixtures>/../../src/js,
# so each side gets a small tree under out/prelude-ab/<side>. Raw "RUN" lines;
# tests/measure/prelude_ab.py gives the verdict.
#   tests/measure/prelude_ab.sh <base revision> [rounds, default 15]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE_REVISION=$1
ROUNDS=${2:-15}
RUNS=${RUNS:-21}
source "$HOME/tools/env.sh"
BUILD=$ROOT/out/prelude-ab
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
rm -rf "$BUILD"
for side in base new; do
    mkdir -p "$BUILD/$side/tests/fixtures" "$BUILD/$side/src"
    cp "$ROOT/tests/fixtures/example.com.html" "$ROOT/tests/fixtures/google-home-tr.html" "$BUILD/$side/tests/fixtures/"
done
git -C "$ROOT" archive "$BASE_REVISION" src/js | tar -x -C "$BUILD/base"
# A module this tree's list names that the base revision has not got (streams.js before #75):
# the base prelude never reads it, but the bench process loads every listed module once.
for module in "$ROOT"/src/js/*.js; do
    [ -f "$BUILD/base/src/js/$(basename "$module")" ] || cp "$module" "$BUILD/base/src/js/"
done
cp -r "$ROOT/src/js" "$BUILD/new/src/js"
SOURCES="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/webcrypto.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c $C/arena.c $C/html_tokenizer.c $C/html_tree.c
         $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c"
CC=${HOST_CC:-cc}
timeout 600 $CC -O2 -g -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -I"$QJS" -I"$C" -I"$ROOT/tests" "$ROOT/tests/measure/prelude_bench.c" $SOURCES \
    "$ROOT/out/host/quickjs.o" "$ROOT/out/host/libregexp.o" "$ROOT/out/host/libunicode.o" "$ROOT/out/host/dtoa.o" -lm -lpthread -o "$BUILD/prelude_bench"
echo "(cc: $($CC --version | head -1)); base $(git -C "$ROOT" rev-parse --short "$BASE_REVISION"), new $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet HEAD -- src/js || echo +dirty); $RUNS runs per process; $ROUNDS rounds; load $(cut -d' ' -f1-3 /proc/loadavg)"
run() {
    timeout 600 "$BUILD/prelude_bench" "$BUILD/$1/tests/fixtures" "$RUNS" | grep -E '^with prelude' | sed "s/^/RUN $2 /"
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
