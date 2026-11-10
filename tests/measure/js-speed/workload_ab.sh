#!/usr/bin/env bash
# A/B of Speedometer workload times on the host for an engine change: two libbrowser.so built
# -O2 like the APK (no timing hooks), one from a saved quickjs.c (A) and one from the tree (B),
# run alternately under SiteProbe with the real runner. Each process runs ITERATIONS iterations
# of the suite; the first is dropped (cold caches, first compile), the rest are printed and
# summarized as min and median per side. Run it with A = the tree's own quickjs.c (A/A) to see
# the noise floor.
#   tests/measure/js-speed/workload_ab.sh <A quickjs.c | A tree> <rounds> <suite>...
# A tree (a checkout with src/c and vendor/quickjs-ng, e.g. a git worktree of an earlier
# commit) builds A wholly from it: for engine updates whose headers changed too.
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
A_SOURCE=$1
ROUNDS=$2
shift 2
SUITES=("$@")
ITERATIONS=${ITERATIONS:-6}
PORT=${PORT:-8031}
QJS=$ROOT/vendor/quickjs-ng
D="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
if ! curl -s -o /dev/null "http://127.0.0.1:$PORT/index.html"; then
    (cd "$ROOT/tests/fixtures/speedometer" && exec timeout 7200 python3 -m http.server "$PORT" --bind 127.0.0.1 >/dev/null 2>&1) &
    sleep 1
fi
for side in A B; do
    B=$ROOT/out/ab-$side
    mkdir -p "$B/qjs"
    # The A side compiles a copy of the vendor directory with its quickjs.c swapped in, so
    # headers match the tree; or, given a tree, that tree's engine and C sources.
    rm -rf "$B/qjs"
    C=$ROOT/src/c
    if [ "$side" = A ] && [ -d "$A_SOURCE/src/c" ]; then
        cp -r "$A_SOURCE/vendor/quickjs-ng" "$B/qjs"
        C=$A_SOURCE/src/c
    else
        cp -r "$QJS" "$B/qjs"
        [ "$side" = A ] && cp "$A_SOURCE" "$B/qjs/quickjs.c"
    fi
    for name in quickjs libregexp libunicode dtoa; do
        timeout 600 gcc -O2 -fPIC $D -w -c "$B/qjs/$name.c" -o "$B/$name.o"
    done
    timeout 600 gcc -O2 -shared -fPIC $D -I"$B/qjs" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
        "$C/timing.c" "$C/jni_bridge.c" "$C/jni_browser.c" "$C/browser.c" "$C/browser_fetch.c $C/browser_ws.c $C/websocket.c" "$C/browser_load.c" "$C/browser_tab.c" $( [ -f "$C/browser_about.c" ] && echo "$C/browser_about.c") $( [ -f "$C/browser_commands.c $C/sources.c $C/table.c $C/panels.c" ] && echo "$C/browser_commands.c") $( [ -f "$C/config.c" ] && echo "$C/config.c $C/config_shipped.c") "$C/url.c" "$C/session.c" "$C/page_store.c" "$C/file_io.c" "$C/text_decode.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" $( [ -f "$C/js_worker.c" ] && echo "$C/js_worker.c") $( [ -f "$C/webcrypto.c" ] && echo "$C/webcrypto.c") "$C/error_log.c" "$C/cookie.c" $( [ -f "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c" ] && echo "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c") "$C/arena.c" \
        "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" "$C/css.c" "$C/style.c" \
        "$B/quickjs.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$B/libbrowser.so"
done
SRC=$ROOT/src/java/dev/meliksah/browser
timeout 600 javac -encoding UTF-8 -d "$ROOT/out/host/java" "$SRC/Browser.java" "$SRC/DisplayList.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/SiteProbe.java" "$ROOT/tests/Screenshot.java"
EVAL='(function () { var c = globalThis.benchmarkClient; if (!c) return "no client"; return "totals " + c._measuredValuesList.map(function (r) { return r.total.toFixed(1); }).join(" "); })()'
A_HASH=$( [ -d "$A_SOURCE" ] && sha256sum "$A_SOURCE/vendor/quickjs-ng/quickjs.c" | cut -c1-12 || sha256sum "$A_SOURCE" | cut -c1-12)
echo "A: $A_SOURCE ($A_HASH); B: tree quickjs.c ($(sha256sum "$QJS/quickjs.c" | cut -c1-12)); $ROUNDS rounds x $ITERATIONS iterations, first dropped"
for suite in "${SUITES[@]}"; do
    for round in $(seq 1 "$ROUNDS"); do
        for side in A B; do
            line=$(timeout 900 java -Xss64m -Dprobe.steps=$((ITERATIONS * 300)) -Dprobe.sleepMs=5 -Dprobe.eval="$EVAL" \
                -Djava.library.path="$ROOT/out/ab-$side" -cp "$ROOT/out/host/java" dev.meliksah.browser.SiteProbe "$ROOT/src/js/prelude.js" \
                "http://127.0.0.1:$PORT/index.html?startAutomatically&iterationCount=$ITERATIONS&suites=$suite" 2>&1 | grep '\[end\]' | sed 's/.*\[end\] //')
            echo "RESULT $suite $side round $round $line"
        done
    done
done
