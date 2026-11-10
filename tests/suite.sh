#!/usr/bin/env bash
# One or more host suites without the rest of tests/run.sh (same flags):
#   tests/suite.sh layout style      (C core suites: layout style css selector forms html_tree)
#   tests/suite.sh web_globals       (JS suites link QuickJS from tests/run.sh's objects)
#   tests/suite.sh browser url session   (the browser core, #67)
#   tests/suite.sh about                 (the about: pages, #84)
#   tests/suite.sh media                 (demuxers, MSE algorithms, #89)
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/out/host
QJS=$ROOT/vendor/quickjs-ng
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
C=$ROOT/src/c
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c $C/text_select.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/js_worker.c $C/webcrypto.c $C/error_log.c $C/cookie.c $C/script_cache.c $C/media.c $C/media_mp4.c $C/media_webm.c $C/media_player.c $C/media_fake.c"
BROWSER="$C/browser.c $C/browser_fetch.c $C/browser_ws.c $C/websocket.c $C/browser_load.c $C/browser_tab.c $C/browser_about.c $C/browser_commands.c $C/sources.c $C/table.c $C/panels.c $C/netlog.c $C/browser_download.c $C/download.c $C/config.c $C/config_shipped.c $C/url.c $C/session.c $C/page_store.c $C/file_io.c $C/text_decode.c"
failed=0
for suite in "$@"; do
    case $suite in
    browser|about|media_element)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$C" -I"$ROOT/src/host" -I"$ROOT/src/win32" -I"$ROOT/src/linux" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" \
            "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" \
            -lm -lpthread -o "$BUILD/test_$suite" ;;
    config)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_config.c" $C/config.c $C/config_shipped.c \
            $C/cookie.c $C/url.c $C/arena.c -lpthread -o "$BUILD/test_$suite" ;;
    media)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_media.c" $C/media.c $C/media_mp4.c $C/media_webm.c \
            -lm -o "$BUILD/test_$suite" ;;
    url|session)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $C/url.c $C/session.c \
            $C/page_store.c $C/file_io.c $C/arena.c -lpthread -o "$BUILD/test_$suite" ;;
    js_*|images|web_globals|error_log|script_cache)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $JS $CORE \
            "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/test_$suite" ;;
    layout)
        # Linked like tests/run.sh does: the suite fails mallocs on purpose through --wrap.
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $CORE -lm -Wl,--wrap=malloc -o "$BUILD/test_$suite" ;;
    text_select)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_text_select.c" $C/text_select.c -lm -o "$BUILD/test_$suite" ;;
    download)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_download.c" $C/download.c -o "$BUILD/test_$suite" ;;
    *)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $CORE -lm -o "$BUILD/test_$suite" ;;
    esac
    echo "== suite $suite"
    (cd "$ROOT" && timeout 300 "$BUILD/test_$suite" "$ROOT/tests/fixtures" "$ROOT/src/js/prelude.js") || failed=$((failed + 1))
done
echo "suites failed $failed"
[ "$failed" -eq 0 ]
