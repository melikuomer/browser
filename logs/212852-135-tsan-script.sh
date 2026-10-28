#!/usr/bin/env bash
# TSan over the threaded suites (browser, media_element, about), same sources as tests/run.sh.
#   tsan.sh <tree>
set -euo pipefail
ROOT=$(cd "$1" && pwd)
BUILD=$ROOT/out/host-tsan
mkdir -p "$BUILD"
QJS=$ROOT/vendor/quickjs-ng
C=$ROOT/src/c
CC=/usr/bin/gcc
SAN="-fsanitize=thread -Wno-error=tsan"
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c $C/text_select.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c"
BROWSER="$C/browser.c $C/browser_fetch.c $C/browser_load.c $C/browser_tab.c $C/browser_about.c $C/browser_commands.c $C/browser_download.c $C/download.c $C/config.c $C/config_shipped.c $C/url.c $C/session.c $C/page_store.c $C/file_io.c $C/text_decode.c"
echo "(tsan cc: $($CC --version | head -1); tree: $(git -C "$ROOT" rev-parse --short HEAD))"
for name in quickjs libregexp libunicode dtoa; do
    timeout 900 $CC -O1 -g -fPIC $SAN $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
done
OBJ="$BUILD/quickjs.o $BUILD/libregexp.o $BUILD/libunicode.o $BUILD/dtoa.o"
failed=0
for suite in browser media_element about; do
    timeout 900 $CC -O1 -g $SAN $DEFINES -Wall -Wextra -Werror -Wno-error=tsan -I"$QJS" -I"$C" -I"$ROOT/src/host" -I"$ROOT/src/win32" -I"$ROOT/src/linux" -I"$ROOT/tests" \
        "$ROOT/tests/test_$suite.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $OBJ -lm -lpthread -o "$BUILD/test_$suite"
    echo "== tsan suite $suite"
    timeout 1200 setarch x86_64 -R "$BUILD/test_$suite" "$ROOT/tests/fixtures" "$ROOT/src/js/prelude.js" || failed=$((failed + 1))
done
echo "tsan suites failed $failed"
