#!/usr/bin/env bash
# Decode time and memory of a 4000x3000 JPEG drawn 412 px wide, before (full size kept) and
# after downsampling. The JPEG is generated (tests/MakeImages.java --large), not committed.
#   tests/measure/images.sh [runs]     default 11
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
RUNS=${1:-11}
# env.sh sets its own CC (zig); the measurement uses gcc 14 like the other host benches.
source "$HOME/tools/env.sh"
CC=${HOST_CC:-/usr/bin/gcc}
if [ ! -f "$BUILD/large-4000x3000.jpg" ]; then
    timeout 300 java "$ROOT/tests/MakeImages.java" "$BUILD/images" --large "$BUILD/large-4000x3000.jpg"
fi
echo "(cc: $($CC --version | head -1); input $(stat -c %s "$BUILD/large-4000x3000.jpg") bytes)"
timeout 600 $CC -O2 -g -D_GNU_SOURCE -Wall -Wextra -Werror -I"$ROOT/src/c" "$ROOT/tests/measure/image_bench.c" "$ROOT/src/c/image.c" \
    "$ROOT/src/c/dom.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/html_tree.c" "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/style.c" "$ROOT/src/c/css.c" "$ROOT/src/c/selector.c" "$ROOT/src/c/form.c" "$ROOT/src/c/layout.c" -lm -ldl -o "$BUILD/image_bench"
timeout 600 $CC -O2 -shared -fPIC -Wall -Wextra "$ROOT/tests/measure/alloc_count.c" -ldl -o "$BUILD/alloc_count.so"
echo "---- with tests/measure/alloc_count.so (memory; run 1 of each mode)"
LD_PRELOAD="$BUILD/alloc_count.so" timeout 600 "$BUILD/image_bench" "$BUILD/large-4000x3000.jpg" 3 412
echo "---- without the shim (times)"
timeout 600 "$BUILD/image_bench" "$BUILD/large-4000x3000.jpg" "$RUNS" 412
