#!/usr/bin/env bash
# html_parse time on the saved site fixtures (tests/measure/parse_bench.c), -O2 like the APK.
#   tests/measure/parse.sh [runs]      default 21
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
CC=${HOST_CC:-/usr/bin/gcc}
RUNS=${1:-21}
CORE="arena html_tokenizer html_tree dom layout selector form image css style"
SOURCES=$(for name in $CORE; do echo "$ROOT/src/c/$name.c"; done)
timeout 600 $CC -O2 -g -funsigned-char -Wall -Wextra -I"$ROOT/src/c" "$ROOT/tests/measure/parse_bench.c" $SOURCES -lm -o "$BUILD/parse_bench"
echo "(cc: $($CC --version | head -1)); tree $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty); $RUNS runs; load $(cut -d' ' -f1-3 /proc/loadavg)"
timeout 600 "$BUILD/parse_bench" "$ROOT/tests/fixtures/sites" "$RUNS" wikipedia github google-home google-search hackernews
