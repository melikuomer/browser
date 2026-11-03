#!/usr/bin/env bash
# A/B of time to first byte through linux_http.c's connection setup (#149), A, B, A2 rotation per
# ~/.claude/skills/ab-measure. A = src/linux/linux_http.c at BASE (a commit), B = the working tree.
#   tests/measure/ttfb_ab.sh BASE ROUNDS LOG host...
#   TTFB_PORT, TTFB_PLAIN, TTFB_REPEAT pass through to ttfb_bench (the loopback fixture run: microseconds).
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BASE=$1
ROUNDS=$2
LOG=$3
shift 3
OUT=$ROOT/out/ttfb
mkdir -p "$OUT"
git -C "$ROOT" show "$BASE:src/linux/linux_http.c" > "$OUT/linux_http_base.c"
FLAGS="-O2 -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror -I$ROOT/vendor/quickjs-ng -I$ROOT/src/c -I$ROOT/src/linux -I/usr/include/freetype2"
LIBS="$ROOT/src/c/url.c $ROOT/src/c/arena.c -lssl -lcrypto -lz -lpthread"
timeout 600 cc $FLAGS -DLINUX_HTTP_C="\"$OUT/linux_http_base.c\"" "$ROOT/tests/measure/ttfb_bench.c" $LIBS -o "$OUT/ttfb_a"
timeout 600 cc $FLAGS -DLINUX_HTTP_C="\"$ROOT/src/linux/linux_http.c\"" "$ROOT/tests/measure/ttfb_bench.c" $LIBS -o "$OUT/ttfb_b"
{
    echo "# ttfb_ab: cc $(cc --version 2>&1 | head -1); flags $FLAGS"
    echo "# A = $BASE:src/linux/linux_http.c, B = working tree $(git -C "$ROOT" rev-parse --short=12 HEAD)$(git -C "$ROOT" diff --quiet HEAD -- src/linux/linux_http.c || echo +dirty)"
    echo "# rounds $ROUNDS, one fresh thread per sample, hosts $*; load at start: $(cut -d' ' -f1-3 /proc/loadavg)"
} > "$LOG"
for round in $(seq 1 "$ROUNDS"); do
    # Rotate the order each round so a load drift does not land on one side.
    case $((round % 3)) in
        0) order="A B A2" ;;
        1) order="B A2 A" ;;
        2) order="A2 A B" ;;
    esac
    for side in $order; do
        binary=$OUT/ttfb_a
        [ "$side" = B ] && binary=$OUT/ttfb_b
        timeout 300 "$binary" "$side" "$round" "$@" >> "$LOG"
    done
done
echo "# load at end: $(cut -d' ' -f1-3 /proc/loadavg)" >> "$LOG"
python3 "$ROOT/tests/measure/ttfb_ab.py" "$LOG" "$([ -n "${TTFB_REPEAT:-}" ] && echo us || echo ms)"
