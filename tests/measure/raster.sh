#!/usr/bin/env bash
# raster.c's cost (#70, tests/measure/raster_bench.c): ms per frame on the site fixtures at
# 412x915 (1x and the phone's 2.625x) and 1920x1080, and ns per item. Built -O2 with gcc
# and with zig cc (clang, the compiler a Windows cross-build would use); each binary runs
# twice so the run-to-run spread under the current load (other lanes share the 2 cores) is
# in the log next to the numbers.
#   tests/measure/raster.sh [runs]      default 21
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source "$HOME/tools/env.sh"
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
RUNS=${1:-21}
FONTS=$ROOT/out/fonts
mkdir -p "$FONTS"
for font in RobotoStatic-Regular.ttf DroidSansMono.ttf; do
    [ -f "$FONTS/$font" ] || cp "/var/lib/lxc/redroid/rootfs/system/fonts/$font" "$FONTS/"
done
[ -f "$FONTS/Ahem.ttf" ] || cp "$ROOT/src/assets/Ahem.ttf" "$FONTS/"
CORE="arena html_tokenizer html_tree dom layout selector form image css style raster"
SOURCES=$(for name in $CORE; do echo "$ROOT/src/c/$name.c"; done)
timeout 600 /usr/bin/gcc -O2 -g -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/measure/raster_bench.c" $SOURCES -lm -o "$BUILD/raster_bench_gcc"
timeout 600 cc -O2 -g -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/measure/raster_bench.c" $SOURCES -lm -o "$BUILD/raster_bench_clang"
SITES="hackernews github wikipedia dotnet google-home kagi kagi-serp marginalia wikipedia-portal"
echo "(tree $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty); runs $RUNS; $(nproc) cores; load $(cut -d' ' -f1-3 /proc/loadavg))"
for compiler in gcc clang; do
    for pass in 1 2; do
        echo "==== $compiler -O2 ($("$( [ $compiler = gcc ] && echo /usr/bin/gcc || echo cc)" --version | head -1)), pass $pass, load $(cut -d' ' -f1-3 /proc/loadavg)"
        timeout 1200 "$BUILD/raster_bench_$compiler" "$ROOT/tests/fixtures/sites" "$FONTS" "$RUNS" $SITES
    done
done
