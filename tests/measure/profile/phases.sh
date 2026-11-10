#!/usr/bin/env bash
# Splits one Speedometer workload's time on the host into style, layout and the rest (JS
# and DOM calls): an -O2 build of libbrowser.so with timing.h's counters (-DBROWSER_TIMING)
# under SiteProbe and the real runner. The counters cover the whole process (page load and
# the probe's own frame layouts too), not only the runner's measured windows, so the split
# is an upper bound for style and layout. A sampling profiler did not work inside the JVM
# (it replaces the timer signal's handler), hence counters.
#   tests/measure/profile/phases.sh <suite>
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
B=$ROOT/out/profile
QJS=$ROOT/vendor/quickjs-ng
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
C=$ROOT/src/c
# As scripts/build.sh: the bytecode cache refuses files from other sources.
ENGINE_ID=$( (cat "$QJS"/*.c "$QJS"/*.h "$C"/*.c "$C"/*.h; echo "$D timing") | sha256sum | cut -c1-16)
timeout 600 gcc -O2 -g -shared -fPIC $D -DBROWSER_TIMING -DBROWSER_ENGINE_ID=\"$ENGINE_ID\" -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$ROOT/tests/measure/profile/onload.c" "$C/timing.c" "$C/jni_bridge.c" "$C/jni_browser.c" "$C/browser.c" "$C/browser_fetch.c $C/browser_ws.c $C/websocket.c" "$C/browser_load.c" "$C/browser_tab.c" "$C/browser_about.c" "$C/browser_commands.c $C/sources.c $C/table.c $C/panels.c" "$C/config.c" "$C/config_shipped.c" "$C/url.c" "$C/session.c" "$C/page_store.c" "$C/file_io.c" "$C/text_decode.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" "$C/js_worker.c" "$C/webcrypto.c" "$C/error_log.c" "$C/cookie.c" "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c" \
    "$C/arena.c" "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" \
    "$C/css.c" "$C/style.c" "$B/quickjs.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$B/libbrowser.so"
SRC=$ROOT/src/java/dev/meliksah/browser
timeout 600 javac -encoding UTF-8 -d "$ROOT/out/host/java" "$SRC/Browser.java" "$SRC/DisplayList.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/SiteProbe.java" "$ROOT/tests/Screenshot.java"
EVAL='(function () { var c = globalThis.benchmarkClient; var r = c._measuredValuesList[0]; if (!r) return "no result"; var t = r.tests[Object.keys(r.tests)[0]]; return "total " + r.total.toFixed(1) + " (" + Object.keys(t.tests).map(function (k) { return k + " sync " + t.tests[k].tests.Sync.toFixed(1) + " async " + t.tests[k].tests.Async.toFixed(1); }).join(", ") + ")"; })()'
start=$(date +%s%N)
# SCRIPT_CACHE=<dir>: run with the bytecode cache there (#63; a second run reads it back).
timeout 600 java -Xss64m -Dprobe.steps=${STEPS:-400} -Dprobe.sleepMs=5 -Dprobe.eval="$EVAL" ${SCRIPT_CACHE:+-Dprobe.scriptCache=$SCRIPT_CACHE} \
    -Djava.library.path="$B" -cp "$ROOT/out/host/java" dev.meliksah.browser.SiteProbe "$ROOT/src/js/prelude.js" \
    "http://127.0.0.1:$PORT/index.html?startAutomatically&iterationCount=1&suites=$1" 2>&1 | grep -E '\[end\]|^phases:|^full restyle|^split|^customs|^innerHTML|^scripts:'
echo "process wall $(( ($(date +%s%N) - start) / 1000000 )) ms"
