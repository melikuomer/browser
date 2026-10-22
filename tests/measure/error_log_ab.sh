#!/usr/bin/env bash
# A/B: error logging compiled in vs -DBROWSER_ERROR_LOG_OFF (every call a no-op), host.
# Page load phases and allocation calls (measure_alloc, example.com / demo / google fixtures,
# n runs each), cost per log call (1e6 calls x 7 rounds), and JNI harness cold start
# (n JVM launches). Every variant runs twice: the spread between two runs of the same build
# is the noise floor a difference has to beat.
#   tests/measure/error_log_ab.sh [runs]     default 21
set -euo pipefail
# m18-only tool (#67 moved page-load orchestration from Java into C; the Java classes it compiles
# are gone). Run it from a checkout of ab1cfa3 (m18): git worktree add /tmp/m18 ab1cfa3.
if [ ! -f "$(cd "$(dirname "$0")/../.." && pwd)/src/java/dev/meliksah/browser/Page.java" ]; then
    echo "$(basename "$0"): m18-only tool; run it from a checkout of ab1cfa3 (see the comment at its top)" >&2
    exit 2
fi
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/measure-ab
mkdir -p "$BUILD"
RUNS=${1:-21}
source "$HOME/tools/env.sh"
CC=${HOST_CC:-/usr/bin/gcc}
QJS=$ROOT/vendor/quickjs-ng
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 $CC -O2 -fPIC $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
QJS_OBJECTS="$BUILD/quickjs.o $BUILD/libregexp.o $BUILD/libunicode.o $BUILD/dtoa.o"
C_SOURCES=$(ls "$ROOT"/src/c/*.c | grep -v jni_bridge)
echo "(cc: $($CC --version | head -1); java: $(java -version 2>&1 | head -1))"
timeout 600 $CC -O2 -shared -fPIC -Wall -Wextra "$ROOT/tests/measure/alloc_count.c" -ldl -o "$BUILD/alloc_count.so"
for variant in on off; do
    FLAG=""
    if [ "$variant" = off ]; then FLAG="-DBROWSER_ERROR_LOG_OFF"; fi
    timeout 600 $CC -O2 -g $DEFINES $FLAG -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" "$ROOT/tests/measure/measure_alloc.c" $C_SOURCES \
        $QJS_OBJECTS -lm -lpthread -ldl -rdynamic -o "$BUILD/measure_alloc-$variant"
    timeout 600 $CC -O2 -g $FLAG -Wall -Wextra -Werror -I"$ROOT/src/c" "$ROOT/tests/measure/error_log_bench.c" "$ROOT/src/c/error_log.c" \
        -lpthread -o "$BUILD/error_log_bench-$variant"
    mkdir -p "$BUILD/lib-$variant"
    timeout 600 $CC -O2 -shared -fPIC $DEFINES $FLAG -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" -I"$JAVA_HOME/include" \
        -I"$JAVA_HOME/include/linux" "$ROOT/src/c/jni_bridge.c" $C_SOURCES $QJS_OBJECTS -lm -lpthread -o "$BUILD/lib-$variant/libbrowser.so"
done
rm -rf "$BUILD/java"
mkdir -p "$BUILD/java"
timeout 600 javac -encoding UTF-8 -d "$BUILD/java" "$ROOT/src/java/dev/meliksah/browser/JsEngine.java" "$ROOT/tests/measure/ColdStart.java"
for repeat in 1 2; do
    for variant in on off; do
        echo "==== $variant, run $repeat"
        echo "-- allocation calls (alloc_count.so) and phase times"
        LD_PRELOAD="$BUILD/alloc_count.so" timeout 600 "$BUILD/measure_alloc-$variant" "$ROOT/tests/fixtures" "$RUNS" | grep -E "^(setup|page|  )" || true
        echo "-- times without the shim"
        timeout 600 "$BUILD/measure_alloc-$variant" "$ROOT/tests/fixtures" "$RUNS"
        echo "-- log call cost"
        timeout 600 "$BUILD/error_log_bench-$variant" 1000000 7
        echo "-- cold start (us, $RUNS JVM launches)"
        starts=""
        for launch in $(seq 1 "$RUNS"); do
            starts="$starts $(timeout 60 java -Djava.library.path="$BUILD/lib-$variant" -cp "$BUILD/java" dev.meliksah.browser.ColdStart)"
        done
        echo "$starts" | tr ' ' '\n' | grep . | sort -n | awk '{v[NR]=$1} END {printf "cold start median %d us (min %d, max %d, n %d)\n", v[int((NR+1)/2)], v[1], v[NR], NR}'
    done
done
