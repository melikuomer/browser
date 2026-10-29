#!/usr/bin/env bash
# #104: builds tests/measure/panels_refresh.c with the shipped compiler (env.sh's zig cc, -O2, as
# scripts/build-linux.sh) against the core on the host platform and runs it; output to
# logs/<HHMMSS>-104-panels-refresh.log. See the .c for what is measured.
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure-panels
mkdir -p "$BUILD" "$ROOT/logs"
QJS=$ROOT/vendor/quickjs-ng
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
eval "$(sed -n '/^CORE=/p;/^JS=/p' "$ROOT/tests/run.sh")"
BROWSER=$(sed -n '/^BROWSER=/,/text_decode.c"/p' "$ROOT/tests/run.sh" | sed 's/^BROWSER="//; s/\\$//; s/"$//' | tr '\n' ' ')
BROWSER=$(eval echo "$BROWSER")
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 cc -O2 -fPIC $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
timeout 600 cc -O2 $DEFINES -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" "$ROOT/tests/measure/panels_refresh.c" "$ROOT/src/host/host_platform.c" \
    $BROWSER $JS $CORE "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/panels_refresh"
LOG=$ROOT/logs/$(date +%H%M%S)-104-panels-refresh.log
{
    echo "# $(cc --version 2>&1 | head -1); -O2; commit $(git -C "$ROOT" rev-parse --short=12 HEAD)$(git -C "$ROOT" diff --quiet HEAD -- src || echo +dirty); load $(cut -d' ' -f1-3 /proc/loadavg)"
    timeout 900 "$BUILD/panels_refresh" "$ROOT/tests/fixtures" "$ROOT/src/js/prelude.js"
} 2>&1 | tee "$LOG"
echo "log: $LOG"
