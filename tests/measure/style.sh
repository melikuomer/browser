#!/usr/bin/env bash
# First-frame style + layout cost on the saved site fixtures (tests/measure/style_bench.c),
# plus the sheet-parse vs cascade split (style_split.c), at -O2 like the APK.
#   tests/measure/style.sh [runs]      default 21
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
CC=${HOST_CC:-/usr/bin/gcc}
RUNS=${1:-21}
CORE="arena html_tokenizer html_tree dom layout selector form image css style"
SOURCES=$(for name in $CORE; do echo "$ROOT/src/c/$name.c"; done)
timeout 600 $CC -O2 -g -funsigned-char -Wall -Wextra -I"$ROOT/src/c" "$ROOT/tests/measure/style_bench.c" $SOURCES -lm -ldl -rdynamic -o "$BUILD/style_bench"
timeout 600 $CC -O2 -g -D_GNU_SOURCE -funsigned-char -I"$ROOT/src/c" "$ROOT/tests/measure/style_split.c" $SOURCES -lm -o "$BUILD/style_split"
if [ ! -f "$BUILD/alloc_count.so" ]; then
    timeout 600 $CC -O2 -shared -fPIC -Wall -Wextra "$ROOT/tests/measure/alloc_count.c" -ldl -o "$BUILD/alloc_count.so"
fi
SITES="hackernews wikipedia kagi duckduckgo google-search"
echo "(cc: $($CC --version | head -1)); tree $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty); width 412; $RUNS runs"
echo "---- counting shim"
LD_PRELOAD="$BUILD/alloc_count.so" timeout 600 "$BUILD/style_bench" "$ROOT/tests/fixtures/sites" "$RUNS" $SITES
echo "---- times only"
timeout 600 "$BUILD/style_bench" "$ROOT/tests/fixtures/sites" "$RUNS" $SITES
echo "---- split: sheet parse vs cascade (5 runs, last shown)"
cd "$ROOT"
for site in wikipedia hackernews kagi duckduckgo; do timeout 120 "$BUILD/style_split" "$site"; done
