#!/usr/bin/env bash
# Rebuilds only out/host/libbrowser.so (what the WPT runner loads), with the flags of
# tests/run.sh. For quick layout iterations; tests/run.sh is still the gate.
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
BUILD=$ROOT/out/host
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c $C/text_select.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/webcrypto.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c"
BROWSER="$C/browser.c $C/browser_fetch.c $C/browser_ws.c $C/websocket.c $C/browser_load.c $C/browser_tab.c $C/browser_about.c $C/browser_commands.c $C/sources.c $C/table.c $C/panels.c $C/chrome.c $C/chrome_phone.c $C/browser_download.c $C/download.c $C/config.c $C/config_shipped.c $C/url.c $C/session.c $C/page_store.c $C/file_io.c $C/text_decode.c"
timeout 600 cc -O1 -g -shared -fPIC $DEFINES -Wall -Wextra -Werror \
    -I"$QJS" -I"$C" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$C/jni_bridge.c" "$C/jni_browser.c" $BROWSER $JS $CORE "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread \
    -o "$BUILD/libbrowser.so"
