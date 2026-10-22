#!/usr/bin/env bash
# #67: page loads of the saved site fixtures, "before" side: the m18 Java shell's load path
# (tests/measure/LoadBench.java) over an -O2 libbrowser.so like the APK's, fixture network,
# median of RUNS loads per site after one warm-up, JNI transitions per load counted.
#   tests/measure/load_bench.sh [runs, default 21] [site ...]
#   MAPS=1 tests/measure/load_bench.sh   also rewrites tests/fixtures/loads/*.map first
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
RUNS=${1:-21}
shift || true
B=$ROOT/out/load-bench
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
D="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
mkdir -p "$B"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$B/$name.o" ] || [ "$QJS/$name.c" -nt "$B/$name.o" ]; then
        timeout 600 gcc -O2 -fPIC $D -w -c "$QJS/$name.c" -o "$B/$name.o"
    fi
done
timeout 600 gcc -O2 -shared -fPIC $D -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$C/timing.c" "$C/jni_bridge.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" "$C/error_log.c" "$C/cookie.c" "$C/script_cache.c" "$C/arena.c" \
    "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" "$C/css.c" "$C/style.c" \
    "$B/quickjs.o" "$B/libregexp.o" "$B/libunicode.o" "$B/dtoa.o" -lm -lpthread -o "$B/libbrowser.so"
SRC=$ROOT/src/java/dev/meliksah/browser
rm -rf "$B/java"
timeout 600 javac -encoding UTF-8 -nowarn -d "$B/java" "$SRC/Page.java" "$SRC/PageScripts.java" "$SRC/JsEngine.java" "$SRC/Dom.java" \
    "$SRC/DisplayList.java" "$SRC/Session.java" "$SRC/PageStore.java" "$ROOT/tests/measure/LoadBench.java" 2>&1 | grep -v '^Note:' || true
FIXTURES=$ROOT/tests/fixtures
SITES=(example=https://example.com/=example.com.html
       hackernews=https://news.ycombinator.com/=sites/hackernews.html
       wikipedia=https://en.m.wikipedia.org/wiki/Web_browser=sites/wikipedia.html
       github=https://github.com/=sites/github.html
       google-home=https://www.google.com/=sites/google-home.html
       kagi=https://kagi.com/=sites/kagi.html
       dotnet=https://dotnet.microsoft.com/en-us/learn/dotnet/hello-world-tutorial/intro=sites/dotnet.html
       marginalia=https://marginalia-search.com/=sites/marginalia.html
       wikipedia-portal=https://www.wikipedia.org/=sites/wikipedia-portal.html
       facebook=https://m.facebook.com/=sites/facebook.html
       google-signin=https://accounts.google.com/v3/signin/identifier=sites/google-signin.html
       kagi-home=https://kagi.com/=sites/kagi-home.html)
if [ "${MAPS:-0}" = 1 ]; then
    timeout 300 java -Djava.library.path="$B" -cp "$B/java" dev.meliksah.browser.LoadBench maps "$FIXTURES" "$FIXTURES/loads" "${SITES[@]}"
fi
NAMES=("$@")
if [ ${#NAMES[@]} -eq 0 ]; then
    for site in "${SITES[@]}"; do
        NAMES+=("${site%%=*}")
    done
fi
echo "(gcc $(gcc -dumpversion) -O2; $(java -version 2>&1 | head -1); load $(cut -d' ' -f1-3 /proc/loadavg); $RUNS runs per site)"
timeout 1800 java -Xss16m -Djava.library.path="$B" -cp "$B/java" dev.meliksah.browser.LoadBench bench "$ROOT/src/js" "$FIXTURES" "$FIXTURES/loads" \
    "$RUNS" "${NAMES[@]}"
