#!/usr/bin/env bash
# Page loads of the saved site fixtures without the bytecode cache, then a first and a second
# visit with it (#63): ScriptCacheBench, one JVM per visit, an -O2 libbrowser.so like the APK's.
# Each round starts from an empty cache directory. Raw lines, no summary.
#   tests/measure/script_cache.sh [rounds, default 5]
set -euo pipefail
# m18-only tool (#67 moved page-load orchestration from Java into C; the Java classes it compiles
# are gone). Run it from a checkout of ab1cfa3 (m18): git worktree add /tmp/m18 ab1cfa3.
if [ ! -f "$(cd "$(dirname "$0")/../.." && pwd)/src/java/dev/meliksah/browser/Page.java" ]; then
    echo "$(basename "$0"): m18-only tool; run it from a checkout of ab1cfa3 (see the comment at its top)" >&2
    exit 2
fi
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
ROUNDS=${1:-5}
B=$ROOT/out/script-cache-bench
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
D="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
mkdir -p "$B"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$B/$name.o" ] || [ "$QJS/$name.c" -nt "$B/$name.o" ]; then
        timeout 600 gcc -O2 -fPIC $D -w -c "$QJS/$name.c" -o "$B/$name.o"
    fi
done
ENGINE_ID=$( (cat "$QJS"/*.c "$QJS"/*.h "$C"/*.c "$C"/*.h; echo "$D") | sha256sum | cut -c1-16)
timeout 600 gcc -O2 -shared -fPIC $D -DBROWSER_ENGINE_ID=\"$ENGINE_ID\" -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$C/timing.c" "$C/jni_bridge.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" "$C/js_worker.c" "$C/webcrypto.c" "$C/error_log.c" "$C/cookie.c" "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c" "$C/arena.c" \
    "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" "$C/css.c" "$C/style.c" \
    "$B/quickjs.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$B/libbrowser.so"
SRC=$ROOT/src/java/dev/meliksah/browser
timeout 600 javac -encoding UTF-8 -d "$B/java" "$SRC/Page.java" "$SRC/PageScripts.java" "$SRC/JsEngine.java" "$SRC/Dom.java" \
    "$SRC/DisplayList.java" "$SRC/Session.java" "$SRC/PageStore.java" "$ROOT/tests/measure/ScriptCacheBench.java" 2>/dev/null
SITES="dotnet=https://dotnet.microsoft.com/en-us/learn/dotnet/hello-world-tutorial/intro facebook=https://m.facebook.com/
google-signin=https://accounts.google.com/v3/signin/identifier kagi-home=https://kagi.com/ marginalia=https://marginalia-search.com/
wikipedia-portal=https://www.wikipedia.org/"
CACHE=$B/cache
echo "(gcc $(gcc -dumpversion), -O2; engine $ENGINE_ID; load $(cut -d' ' -f1-3 /proc/loadavg); $ROUNDS rounds)"
run() {
    timeout 600 java -Djava.library.path="$B" -cp "$B/java" dev.meliksah.browser.ScriptCacheBench "$ROOT/src/js/prelude.js" \
        "$ROOT/tests/fixtures/sites" "$1" $SITES 2>&1 | grep '^RESULT' | sed "s/^RESULT/RESULT $2/"
}
for round in $(seq 1 "$ROUNDS"); do
    rm -rf "$CACHE"
    run - "round $round nocache"
    run "$CACHE" "round $round visit1"
    run "$CACHE" "round $round visit2"
    echo "round $round cache: $(ls "$CACHE" | wc -l) files, $(du -sb "$CACHE" | cut -f1) bytes"
done
