#!/usr/bin/env bash
# First-visit cost of the bytecode cache (#65): JS-thread script time (compile + cache read +
# cache write, timing.h's counters) with no cache, twice (A/A: the noise floor), and with an
# empty cache (visit 1) followed by a second visit on what visit 1 wrote. Workloads: the
# Speedometer Editor-CodeMirror and NewsSite-Nuxt suites under SiteProbe, and the six saved
# site fixtures under ScriptCacheBench. One JVM per run; the four configurations rotate their
# order every round so drift lands on all of them. -O2 timing build like phases.sh.
# Raw "RUN" lines; tests/measure/script_cache_first_visit.py turns them into the verdict.
#   tests/measure/script_cache_first_visit.sh [rounds, default 15]
set -euo pipefail
# m18-only tool (#67 moved page-load orchestration from Java into C; the Java classes it compiles
# are gone). Run it from a checkout of ab1cfa3 (m18): git worktree add /tmp/m18 ab1cfa3.
if [ ! -f "$(cd "$(dirname "$0")/../.." && pwd)/src/java/dev/meliksah/browser/Page.java" ]; then
    echo "$(basename "$0"): m18-only tool; run it from a checkout of ab1cfa3 (see the comment at its top)" >&2
    exit 2
fi
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ROUNDS=${1:-15}
B=$ROOT/out/script-cache-ab
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
D="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
mkdir -p "$B"
PORT=${PORT:-8031}
if ! curl -s -o /dev/null "http://127.0.0.1:$PORT/index.html"; then
    (cd "$ROOT/tests/fixtures/speedometer" && exec timeout 7200 python3 -m http.server "$PORT" --bind 127.0.0.1 >/dev/null 2>&1) &
    sleep 1
fi
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$B/$name.o" ] || [ "$QJS/$name.c" -nt "$B/$name.o" ]; then
        timeout 600 gcc -O2 -g -fPIC $D -DBROWSER_TIMING -w -c "$QJS/$name.c" -o "$B/$name.o"
    fi
done
# EXTRA_CFLAGS: a measurement variant of the library (the engine objects are not rebuilt).
ENGINE_ID=$( (cat "$QJS"/*.c "$QJS"/*.h "$C"/*.c "$C"/*.h; echo "$D timing ${EXTRA_CFLAGS:-}") | sha256sum | cut -c1-16)
timeout 600 gcc -O2 -g -shared -fPIC $D -DBROWSER_TIMING ${EXTRA_CFLAGS:-} -DBROWSER_ENGINE_ID=\"$ENGINE_ID\" -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$ROOT/tests/measure/profile/onload.c" "$C/timing.c" "$C/jni_bridge.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" "$C/js_worker.c" "$C/webcrypto.c" "$C/error_log.c" "$C/cookie.c" \
    "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c" "$C/arena.c" "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" \
    "$C/css.c" "$C/style.c" "$B/quickjs.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$B/libbrowser.so"
SRC=$ROOT/src/java/dev/meliksah/browser
rm -rf "$B/java"
timeout 600 javac -encoding UTF-8 -d "$B/java" "$SRC/Page.java" "$SRC/PageScripts.java" "$SRC/JsEngine.java" "$SRC/Dom.java" \
    "$SRC/DisplayList.java" "$SRC/Session.java" "$SRC/PageStore.java" "$ROOT/tests/Screenshot.java" "$ROOT/tests/SiteProbe.java" \
    "$ROOT/tests/measure/ScriptCacheBench.java" 2>/dev/null
SITES="dotnet=https://dotnet.microsoft.com/en-us/learn/dotnet/hello-world-tutorial/intro facebook=https://m.facebook.com/
google-signin=https://accounts.google.com/v3/signin/identifier kagi-home=https://kagi.com/ marginalia=https://marginalia-search.com/
wikipedia-portal=https://www.wikipedia.org/"
EVAL='(function () { var r = globalThis.benchmarkClient._measuredValuesList[0]; return r ? "total " + r.total.toFixed(1) : "no result"; })()'
# One run: workload, configuration label, cache directory or "-". Prints the timing line
# prefixed with RUN <workload> <label>, plus ScriptCacheBench's per-fixture RESULT lines.
run() {
    local workload=$1 label=$2 cache=$3 output
    if [ "$workload" = sites ]; then
        output=$(timeout 600 java -Djava.library.path="$B" -cp "$B/java" dev.meliksah.browser.ScriptCacheBench "$ROOT/src/js/prelude.js" \
            "$ROOT/tests/fixtures/sites" "$cache" $SITES 2>&1)
    else
        local option=""
        [ "$cache" != - ] && option="-Dprobe.scriptCache=$cache"
        output=$(timeout 600 java -Xss64m -Dprobe.steps=${STEPS:-400} -Dprobe.sleepMs=5 -Dprobe.eval="$EVAL" $option \
            -Djava.library.path="$B" -cp "$B/java" dev.meliksah.browser.SiteProbe "$ROOT/src/js/prelude.js" \
            "http://127.0.0.1:$PORT/index.html?startAutomatically&iterationCount=1&suites=$workload" 2>&1)
    fi
    echo "$output" | grep '^scripts:' | sed "s/^/RUN $workload $label /"
    echo "$output" | grep '^RESULT' | sed "s/^/RUN-DETAIL $workload $label /" || true
}
echo "(gcc $(gcc -dumpversion), -O2 timing build ${EXTRA_CFLAGS:-}; engine $ENGINE_ID; $(nproc) cores; load $(cut -d' ' -f1-3 /proc/loadavg); $ROUNDS rounds)"
for round in $(seq 1 "$ROUNDS"); do
    case $(( round % 3 )) in
    1) order="nocache-a visit nocache-b" ;;
    2) order="visit nocache-b nocache-a" ;;
    *) order="nocache-b nocache-a visit" ;;
    esac
    for workload in Editor-CodeMirror NewsSite-Nuxt sites; do
        for config in $order; do
            case $config in
            visit)
                rm -rf "$B/cache"
                run "$workload" visit1 "$B/cache"
                run "$workload" visit2 "$B/cache"
                echo "CACHE $workload $(ls "$B/cache" | wc -l) files $(du -sb "$B/cache" | cut -f1) bytes"
                ;;
            *) run "$workload" "$config" - ;;
            esac
        done
    done
    echo "round $round done, load $(cut -d' ' -f1-3 /proc/loadavg)"
done
