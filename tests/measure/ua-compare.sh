#!/usr/bin/env bash
# #86: what changes when sites are told our own User-Agent instead of Chrome's.
#   tests/measure/ua-compare.sh fixtures      every saved site (tests/fixtures/loads/*.map) through
#                                             site_probe, fixtures only: the answers are recorded, so
#                                             only what the pages' own scripts do with the UA differs
#   tests/measure/ua-compare.sh live url...   real sites through UaProbe (Browser.java's network, so
#                                             https), one load per UA each, fresh profile per UA
# Prints one line per site and UA; the table in NOTES.md "#86" is made from these lines.
set -uo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
MODE=${1:-fixtures}
shift || true
if [ "$MODE" = fixtures ]; then
    timeout 900 "$ROOT/tests/build-site-probe.sh" >/dev/null
    for map in "$ROOT"/tests/fixtures/loads/*.map; do
        name=$(basename "$map" .map)
        url=$(head -1 "$map" | cut -f1)
        for ua in chrome honest; do
            line=$(timeout 180 "$ROOT/out/host/site_probe" --prelude "$ROOT/src/js/prelude.js" --map "$map" --fixtures "$ROOT/tests/fixtures" \
                --fixtures-only --virtual --run-ms 3000 --ua "$ua" --summary "$url" 2>/dev/null | grep '^\[summary\]')
            echo "[fixture] $name | $ua | ${line#\[summary\] }"
        done
    done
    exit 0
fi
# live: the JNI library and classes as tests/run.sh builds them
BUILD=$ROOT/out/host
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/webcrypto.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c"
BROWSER="$C/browser.c $C/browser_fetch.c $C/browser_ws.c $C/websocket.c $C/browser_load.c $C/browser_tab.c $C/browser_about.c $C/browser_commands.c $C/sources.c $C/table.c $C/panels.c $C/netlog.c $C/chrome.c $C/chrome_phone.c $C/config.c $C/config_shipped.c $C/url.c $C/session.c $C/page_store.c $C/file_io.c $C/text_decode.c"
timeout 900 cc -O1 -g -shared -fPIC $DEFINES -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$C/jni_bridge.c" "$C/jni_browser.c" $BROWSER $JS $CORE "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" \
    -lm -lpthread -o "$BUILD/libbrowser.so"
J=$ROOT/src/java/dev/meliksah/browser
mkdir -p "$BUILD/java"
timeout 600 javac -encoding UTF-8 -nowarn -d "$BUILD/java" "$J/Browser.java" "$J/DisplayList.java" "$J/JsEngine.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/measure/UaProbe.java" 2>&1 | grep -v '^Note:' || true
timeout 1800 java -Djava.library.path="$BUILD" -cp "$BUILD/java" dev.meliksah.browser.UaProbe "$ROOT/src/js" 3000 "$@"
