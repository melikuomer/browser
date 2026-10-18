#!/usr/bin/env bash
# Allocation and time measurement of one page load (tests/measure/measure_alloc.c).
# Builds with -O2 (the APK's level), then runs twice: under the counting shim for
# allocator calls and peak bytes, and without it for times.
#   tests/measure/run.sh [runs]     default 21
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
QJS=$ROOT/vendor/quickjs-ng
CC=${HOST_CC:-/usr/bin/gcc}
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
RUNS=${1:-21}
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 $CC -O2 $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
C_SOURCES=$(ls "$ROOT"/src/c/*.c | grep -v jni_bridge)
timeout 600 $CC -O2 -g $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" "$ROOT/tests/measure/measure_alloc.c" $C_SOURCES \
    "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -ldl -rdynamic -o "$BUILD/measure_alloc"
timeout 600 $CC -O2 -shared -fPIC -Wall -Wextra "$ROOT/tests/measure/alloc_count.c" -ldl -o "$BUILD/alloc_count.so"
echo "(cc: $($CC --version | head -1))"
echo "---- with tests/measure/alloc_count.so"
LD_PRELOAD="$BUILD/alloc_count.so" timeout 600 "$BUILD/measure_alloc" "$ROOT/tests/fixtures" "$RUNS"
echo "---- without the shim (times only)"
timeout 600 "$BUILD/measure_alloc" "$ROOT/tests/fixtures" "$RUNS"
# Page store layouts and cold-start restore (Java; RestoreBench needs the host JNI library
# that tests/run.sh builds into out/host).
source "$HOME/tools/env.sh"
JAVA_OUT=$BUILD/java
rm -rf "$JAVA_OUT"
mkdir -p "$JAVA_OUT"
JAVA_SOURCES="Session PageStore Page Dom JsEngine DisplayList PageScripts Tab"
timeout 600 javac -encoding UTF-8 -d "$JAVA_OUT" $(for name in $JAVA_SOURCES; do echo "$ROOT/src/java/dev/meliksah/browser/$name.java"; done) \
    "$ROOT/tests/measure/PageStoreBench.java" "$ROOT/tests/measure/RestoreBench.java"
echo "---- page store layouts"
timeout 600 java -cp "$JAVA_OUT" dev.meliksah.browser.PageStoreBench "$BUILD/pagestore"
echo "---- cold-start restore, 10 tabs x 20 entries"
if [ ! -f "$ROOT/out/host/libbrowser.so" ]; then
    echo "out/host/libbrowser.so missing: run tests/run.sh first"
    exit 1
fi
rm -rf "$BUILD/restore"
timeout 600 java -Djava.library.path="$ROOT/out/host" -cp "$JAVA_OUT" dev.meliksah.browser.RestoreBench "$ROOT/tests/fixtures" "$BUILD/restore"
# Web-globals prelude cost per page (milestone 5.1).
timeout 600 $CC -O2 -g $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/tests" "$ROOT/tests/measure/prelude_bench.c" $C_SOURCES \
    "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/prelude_bench"
echo "---- prelude cost per page"
timeout 600 "$BUILD/prelude_bench" "$ROOT/tests/fixtures" 21
