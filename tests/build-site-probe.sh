#!/usr/bin/env bash
# Builds out/host/site_probe (tests/site_probe.c): the browser core on the host platform, -O1 -g
# like the host suites (OPT=-O2 for measurements), against tests/run.sh's QuickJS objects.
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/out/host
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
CC=${HOST_CC:-cc}
OPT=${OPT:--O1 -g}
mkdir -p "$BUILD"
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 $CC -O1 -g -fPIC $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c $C/raster.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/webcrypto.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c"
BROWSER="$C/browser.c $C/browser_fetch.c $C/browser_ws.c $C/websocket.c $C/browser_load.c $C/browser_tab.c $C/browser_about.c $C/browser_commands.c $C/sources.c $C/table.c $C/panels.c $C/netlog.c $C/browser_download.c $C/download.c $C/config.c $C/config_shipped.c $C/url.c $C/session.c $C/page_store.c $C/file_io.c $C/text_decode.c"
timeout 600 $CC $OPT $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$C" -I"$ROOT/tests" -I"$ROOT/src/host" \
    "$ROOT/tests/site_probe.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE \
    "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/site_probe"
