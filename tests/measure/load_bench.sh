#!/usr/bin/env bash
# #67 page-load A/B: A = the m18 Java shell's load path (tests/measure/LoadBench.java over the
# m18 tree, git archive of BEFORE_REV), B = the browser core in C behind Browser.java
# (tests/measure/LoadBenchCore.java over this tree), A2 = A again (the A/A noise floor). Same
# fixture network (tests/fixtures/loads/<site>.map, answered at once, images 404), same gcc -O2
# library, same JVM. Rounds rotate A, B, A2; one JVM per side per round, each site loaded RUNS
# times after one warm-up (median per process). Raw RESULT lines go to stdout; the verdict is
# tests/measure/load_bench.py <log>.
#   tests/measure/load_bench.sh [rounds, default 15] [runs per site, default 5] [site ...]
#   MAPS=1 ...   also rewrites tests/fixtures/loads/*.map first (needs the m18 tree's resolver)
#   A_KIND=core BEFORE_REV=<rev> ...   A is the browser core at <rev> instead (LoadBenchCore over
#                that revision's src/c, src/java and src/js; the harness is this tree's): a core
#                change measured against the core before it (#75)
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source "$ROOT/scripts/zig-cache.sh"
ROUNDS=${1:-15}
RUNS=${2:-5}
shift 2 || shift $# || true
BEFORE_REV=${BEFORE_REV:-ab1cfa3}
A_KIND=${A_KIND:-m18}
B=$ROOT/out/load-bench
QJS=$ROOT/vendor/quickjs-ng
D="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
mkdir -p "$B"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$B/$name.o" ] || [ "$QJS/$name.c" -nt "$B/$name.o" ]; then
        timeout 600 gcc -O2 -fPIC $D -w -c "$QJS/$name.c" -o "$B/$name.o"
    fi
done
QJS_OBJECTS="$B/quickjs.o $B/libregexp.o $B/libunicode.o $B/dtoa.o"
COMMON="arena html_tokenizer html_tree dom layout selector form image css style js_seam js_dom js_web error_log cookie script_cache timing"
# A: the m18 tree (or with A_KIND=core the core at BEFORE_REV), from git (never a binary built earlier).
rm -rf "$B/m18" && mkdir -p "$B/m18" "$B/a"
git -C "$ROOT" archive "$BEFORE_REV" src | tar -x -C "$B/m18"
A_SOURCES=""
A_NAMES="$COMMON jni_bridge"
[ "$A_KIND" = core ] && A_NAMES="$COMMON jni_bridge jni_browser browser browser_fetch browser_load browser_tab url session page_store file_io text_decode"
# js_worker (#83), browser_about (#84) and browser_commands (#85) exist from those items on; a
# base before them has none to build.
# browser_download/download (#134) and sources/table/panels (#104) likewise.
for name in $A_NAMES js_worker webcrypto browser_about browser_commands browser_download download sources table panels netlog chrome chrome_phone config config_shipped media media_mp4 media_webm media_player media_fake; do
    case $name in js_worker|webcrypto|browser_about|browser_commands|browser_download|download|sources|table|panels|netlog|chrome|chrome_phone|config|config_shipped|media*) [ -f "$B/m18/src/c/$name.c" ] || continue ;; esac
    A_SOURCES="$A_SOURCES $B/m18/src/c/$name.c"
done
timeout 600 gcc -O2 -shared -fPIC $D -I"$QJS" -I"$B/m18/src/c" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    $A_SOURCES $QJS_OBJECTS -lm -lpthread -o "$B/a/libbrowser.so"
M18=$B/m18/src/java/dev/meliksah/browser
rm -rf "$B/a/java"
if [ "$A_KIND" = core ]; then
    # A module this tree's harness lists that BEFORE_REV has not got is never read by its
    # prelude; Browser.java there lists its own modules, so nothing to add.
    timeout 600 javac -encoding UTF-8 -nowarn -d "$B/a/java" "$M18/Browser.java" "$M18/DisplayList.java" "$ROOT/tests/HostSkin.java" \
        "$ROOT/tests/measure/LoadBenchCore.java" 2>&1 | grep -v '^Note:' || true
else
    timeout 600 javac -encoding UTF-8 -nowarn -d "$B/a/java" "$M18/Page.java" "$M18/PageScripts.java" "$M18/JsEngine.java" "$M18/Dom.java" \
        "$M18/DisplayList.java" "$M18/Session.java" "$M18/PageStore.java" "$ROOT/tests/measure/LoadBench.java" 2>&1 | grep -v '^Note:' || true
fi
# B: this tree.
mkdir -p "$B/b"
B_SOURCES=""
for name in $COMMON js_worker webcrypto media media_mp4 media_webm media_player media_fake jni_bridge jni_browser browser browser_fetch browser_load browser_tab browser_about browser_commands sources table panels netlog chrome chrome_phone browser_download download config config_shipped url session page_store file_io text_decode; do
    B_SOURCES="$B_SOURCES $ROOT/src/c/$name.c"
done
timeout 600 gcc -O2 -shared -fPIC $D -I"$QJS" -I"$ROOT/src/c" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    $B_SOURCES $QJS_OBJECTS -lm -lpthread -o "$B/b/libbrowser.so"
J=$ROOT/src/java/dev/meliksah/browser
rm -rf "$B/b/java"
timeout 600 javac -encoding UTF-8 -nowarn -d "$B/b/java" "$J/Browser.java" "$J/DisplayList.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/measure/LoadBenchCore.java" 2>&1 | grep -v '^Note:' || true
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
    timeout 300 java -Djava.library.path="$B/a" -cp "$B/a/java" dev.meliksah.browser.LoadBench maps "$FIXTURES" "$FIXTURES/loads" "${SITES[@]}"
fi
NAMES=("$@")
if [ ${#NAMES[@]} -eq 0 ]; then
    for site in "${SITES[@]}"; do
        NAMES+=("${site%%=*}")
    done
fi
# Each bench JVM writes its session, cache or page store under RUN_DIR; the trap removes it on
# every exit, a failed or timed-out side included. Under out/, not /tmp: /tmp is RAM on this VM.
RUN_DIR=$(mktemp -d "$B/run.XXXXXX")
trap 'rm -rf "$RUN_DIR"' EXIT
echo "(gcc $(gcc -dumpversion) -O2 both sides; $(java -version 2>&1 | head -1); A = $BEFORE_REV ($A_KIND), B = $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty);"
echo " $ROUNDS rounds x A,B,A2, $RUNS loads per site per process after 1 warm-up; load at start $(cut -d' ' -f1-3 /proc/loadavg))"
side() {
    local files
    files=$(mktemp -d "$RUN_DIR/$1.XXXXXX")
    case $1 in
        A|A2) timeout 1800 java -Xss16m -Dloadbench.files="$files" -Djava.library.path="$B/a" -cp "$B/a/java" dev.meliksah.browser.$([ "$A_KIND" = core ] && echo LoadBenchCore || echo LoadBench) \
                  bench "$B/m18/src/js" "$FIXTURES" "$FIXTURES/loads" "$RUNS" "${NAMES[@]}" ;;
        B) timeout 1800 java -Xss16m -Dloadbench.files="$files" -Djava.library.path="$B/b" -cp "$B/b/java" dev.meliksah.browser.LoadBenchCore bench "$ROOT/src/js" "$FIXTURES" \
                "$FIXTURES/loads" "$RUNS" "${NAMES[@]}" ;;
    esac
    # A failing side never gets here (set -e); the EXIT trap removes RUN_DIR then.
    rm -rf "$files"
}
for round in $(seq 1 "$ROUNDS"); do
    for which in A B A2; do
        side $which | grep '^RESULT\|^TIMEOUT' | sed "s/^/$which $round /"
    done
    echo "round $round done, load $(cut -d' ' -f1-3 /proc/loadavg)"
done
