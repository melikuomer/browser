#!/usr/bin/env bash
# Host tests. Builds the C core (QuickJS + src/c) for this machine with the same defines
# the APK uses and runs every suite; each prints its own "passed N failed N skipped N".
#   tests/run.sh                                     zig cc (env.sh's cc), all suites
#   HOST_CC=/usr/bin/gcc SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=undefined" tests/run.sh
#                                                    the C suites under ASan+UBSan; the JNI
#                                                    suites are skipped (see below)
# zig cc silently ignores -fsanitize=address, so sanitized runs need gcc.
set -euo pipefail
# The build VM keeps its toolchains under ~/tools; anywhere else they are expected on PATH.
if [ -f "$HOME/tools/env.sh" ]; then source "$HOME/tools/env.sh"; fi
source "$(dirname "$0")/../scripts/zig-cache.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/out/host${SANITIZE:+-sanitized}
mkdir -p "$BUILD"
QJS=$ROOT/vendor/quickjs-ng
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
SANITIZE=${SANITIZE:-}
CC=${HOST_CC:-cc}
FIXTURES=$ROOT/tests/fixtures
CORE="$ROOT/src/c/arena.c $ROOT/src/c/html_tokenizer.c $ROOT/src/c/html_tree.c $ROOT/src/c/dom.c $ROOT/src/c/layout.c $ROOT/src/c/selector.c $ROOT/src/c/form.c $ROOT/src/c/image.c $ROOT/src/c/css.c $ROOT/src/c/style.c $ROOT/src/c/text_select.c"
# The JS side: the seam, the DOM bindings, and QuickJS itself.
JS="$ROOT/src/c/js_seam.c $ROOT/src/c/js_dom.c $ROOT/src/c/js_web.c $ROOT/src/c/js_worker.c $ROOT/src/c/webcrypto.c $ROOT/src/c/error_log.c $ROOT/src/c/cookie.c $ROOT/src/c/script_cache.c $ROOT/src/c/media.c $ROOT/src/c/media_mp4.c $ROOT/src/c/media_webm.c $ROOT/src/c/media_player.c $ROOT/src/c/media_fake.c"
WARNINGS="-Wall -Wextra -Werror"
echo "(host cc: $($CC --version 2>&1 | head -1); sanitize: ${SANITIZE:-none})"
# QuickJS objects only rebuild when the vendored sources are newer; they dominate build time.
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 $CC -O1 -g -fPIC $SANITIZE $DEFINES -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
QJS_OBJECTS="$BUILD/quickjs.o $BUILD/libregexp.o $BUILD/libunicode.o $BUILD/dtoa.o"
JS_SUITES="js_seam js_dom js_lifetime js_timers js_events js_scripts js_forms js_frames js_workers images web_globals error_log script_cache"
for suite in $JS_SUITES; do
    timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/tests" \
        "$ROOT/tests/test_$suite.c" $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_$suite"
done
# The browser core (#67) on the host platform (src/host): loads, fetches, tabs, session.
BROWSER="$ROOT/src/c/browser.c $ROOT/src/c/browser_fetch.c $ROOT/src/c/browser_ws.c $ROOT/src/c/websocket.c $ROOT/src/c/browser_load.c $ROOT/src/c/browser_tab.c $ROOT/src/c/browser_about.c $ROOT/src/c/browser_commands.c $ROOT/src/c/sources.c $ROOT/src/c/table.c $ROOT/src/c/panels.c $ROOT/src/c/netlog.c $ROOT/src/c/chrome.c $ROOT/src/c/chrome_phone.c $ROOT/src/c/browser_download.c $ROOT/src/c/download.c $ROOT/src/c/config.c $ROOT/src/c/config_shipped.c $ROOT/src/c/url.c \
    $ROOT/src/c/session.c $ROOT/src/c/page_store.c $ROOT/src/c/file_io.c $ROOT/src/c/text_decode.c"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/src/win32" -I"$ROOT/src/linux" -I"$ROOT/tests" \
    "$ROOT/tests/test_browser.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_browser"
# WebSocket (#193) through the whole core and a real socket to tests/ws_server.py (python3, stdlib).
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/src/win32" -I"$ROOT/src/linux" -I"$ROOT/tests" \
    "$ROOT/tests/test_js_websocket.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_js_websocket"
# The media element and MSE (#89) through the whole core on the host platform's fake decoder.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" \
    "$ROOT/tests/test_media_element.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_media_element"
# The about: pages (#84) over the same core.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" \
    "$ROOT/tests/test_about.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_about"
# Panels (#104): sources' rows, the table's window, the panel tree from config, panels end to end.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" \
    "$ROOT/tests/test_panels.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_panels"
# The network log (#112): every kind of request from a page served in-process, the view, HAR.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" \
    "$ROOT/tests/test_network.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_network"
# The desktop chrome (#105): editors, the URL field's Enter, the list and hits chrome_build makes.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/host" -I"$ROOT/tests" \
    "$ROOT/tests/test_chrome.c" "$ROOT/src/host/host_platform.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/test_chrome"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_selector.c" $CORE -lm -o "$BUILD/test_selector"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_arena.c" "$ROOT/src/c/arena.c" -o "$BUILD/test_arena"
# Text selection over a display list (#133): the list bytes and a measure are its only inputs.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_text_select.c" "$ROOT/src/c/text_select.c" -lm -o "$BUILD/test_text_select"
# Download names and trigger rules (#134): pure functions.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_download.c" "$ROOT/src/c/download.c" -o "$BUILD/test_download"
# The software renderer (#70) stands alone: the list bytes are its only input.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_raster.c" "$ROOT/src/c/raster.c" "$ROOT/src/c/arena.c" -lm -o "$BUILD/test_raster"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_html_tokenizer.c" "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/arena.c" -o "$BUILD/test_html_tokenizer"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_html_tree.c" $CORE -lm -o "$BUILD/test_html_tree"
# --wrap=malloc: test_layout fails mallocs on purpose to reach the out-of-memory paths.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_layout.c" $CORE "$ROOT/src/c/raster.c" -lm -Wl,--wrap=malloc -o "$BUILD/test_layout"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_forms.c" $CORE -lm -o "$BUILD/test_forms"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_css.c" $CORE -lm -o "$BUILD/test_css"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_style.c" $CORE -lm -o "$BUILD/test_style"

timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/html5lib_tool.c" $CORE -lm -o "$BUILD/html5lib_tool"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_cookies.c" "$ROOT/src/c/cookie.c" "$ROOT/src/c/arena.c" -lpthread -o "$BUILD/test_cookies"
# The browser core's own pieces (#67): URL rules, session file and page store.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_url.c" "$ROOT/src/c/url.c" "$ROOT/src/c/arena.c" -o "$BUILD/test_url"
# Undoing Content-Encoding where the platform's HTTP stack did not (#187); inflate is stb_image's, in CORE.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_content_encoding.c" "$ROOT/src/c/content_encoding.c" $CORE -lm -o "$BUILD/test_content_encoding"
# The media core (#89): demuxers, MIME rules, track buffers and the MSE algorithms; platform-free.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_media.c" "$ROOT/src/c/media.c" "$ROOT/src/c/media_mp4.c" "$ROOT/src/c/media_webm.c" -lm -o "$BUILD/test_media"
# What the phone's MediaCodec is handed (#91): codec strings, csd-N, Annex B, YUV and PCM layouts.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_mediacodec.c" "$ROOT/src/c/mediacodec_config.c" "$ROOT/src/c/media.c" "$ROOT/src/c/media_mp4.c" "$ROOT/src/c/media_webm.c" \
    -lm -o "$BUILD/test_mediacodec"
# The phone's media platform (#91, media_android.c) on a fake NDK (tests/fake_ndk): held pictures,
# end of stream, flush, surfaces and the AAudio clock. jni.h is the JDK's; the fake answers for
# dlopen/dlsym (the API 36 codec store) and the clock.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/tests/fake_ndk/include" -I"$ROOT/tests/fake_ndk" -I"$JAVA_HOME/include" \
    -I"$JAVA_HOME/include/linux" -I"$ROOT/src/c" -I"$ROOT/tests" -Ddlopen=fake_dlopen -Ddlsym=fake_dlsym -Dclock_gettime=fake_clock_gettime \
    "$ROOT/tests/test_media_android.c" "$ROOT/tests/fake_ndk/fake_ndk.c" "$ROOT/src/c/media_android.c" "$ROOT/src/c/mediacodec_config.c" \
    -o "$BUILD/test_media_android"
# Windows' media platform (#101, src/win32/win32_media.c) on fake MFTs and a fake WASAPI endpoint
# (tests/fake_win32: stand-ins for the Windows headers it includes, and the objects behind them).
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/tests/fake_win32/include" -I"$ROOT/tests/fake_win32" -I"$ROOT/src/c" -I"$ROOT/src/win32" \
    -I"$ROOT/tests" "$ROOT/tests/test_media_windows.c" "$ROOT/tests/fake_win32/fake_win32.c" "$ROOT/src/win32/win32_media.c" \
    "$ROOT/src/c/mediacodec_config.c" -lpthread -o "$BUILD/test_media_windows"
# The Linux skin's libavcodec/swscale glue (#109): linux_media.c included whole, its allocations on
# guard pages (an overrun by libswscale is invisible to ASan), against the system's libavcodec.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/src/linux" -I/usr/include/freetype2 -I"$ROOT/tests" \
    "$ROOT/tests/test_linux_media.c" "$ROOT/src/c/media_fake.c" -lasound -lavcodec -lswscale -lswresample -lavutil -lm -lpthread \
    -o "$BUILD/test_linux_media"
# The Linux skin's connection setup (#149): linux_http.c included whole, the resolver faked, the
# sockets real on loopback (RFC 8305 lookups and connection racing).
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$QJS" -I"$ROOT/src/c" -I"$ROOT/src/linux" -I/usr/include/freetype2 -I"$ROOT/tests" \
    "$ROOT/tests/test_linux_http.c" "$ROOT/src/c/url.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/websocket.c" "$ROOT/src/c/webcrypto.c" -lssl -lcrypto -lz -lpthread -o "$BUILD/test_linux_http"
# WebSocket framing and handshake (#193): the sans-io state machine every skin but Windows runs.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_websocket.c" "$ROOT/src/c/websocket.c" "$ROOT/src/c/webcrypto.c" -o "$BUILD/test_websocket"
# The config tree (#86): grammar, resolution, generations.
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_config.c" "$ROOT/src/c/config.c" "$ROOT/src/c/config_shipped.c" "$ROOT/src/c/cookie.c" "$ROOT/src/c/url.c" \
    "$ROOT/src/c/arena.c" -lpthread -o "$BUILD/test_config"
timeout 600 $CC -O1 -g $SANITIZE $DEFINES $WARNINGS -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/test_session.c" "$ROOT/src/c/session.c" "$ROOT/src/c/page_store.c" "$ROOT/src/c/file_io.c" "$ROOT/src/c/url.c" \
    "$ROOT/src/c/arena.c" -lpthread -o "$BUILD/test_session"

# Every suite runs even if an earlier one fails; the exit status covers all of them.
failed_suites=0
echo "== suite arena"
timeout 120 "$BUILD/test_arena" || failed_suites=$((failed_suites + 1))
echo "== suite raster"
timeout 120 "$BUILD/test_raster" || failed_suites=$((failed_suites + 1))
echo "== suite text_select"
timeout 120 "$BUILD/test_text_select" || failed_suites=$((failed_suites + 1))
echo "== suite download"
timeout 120 "$BUILD/test_download" || failed_suites=$((failed_suites + 1))
echo "== suite html_tokenizer"
timeout 120 "$BUILD/test_html_tokenizer" || failed_suites=$((failed_suites + 1))
echo "== suite html_tree"
timeout 120 "$BUILD/test_html_tree" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite layout"
timeout 120 "$BUILD/test_layout" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite css"
timeout 120 "$BUILD/test_css" || failed_suites=$((failed_suites + 1))
echo "== suite style"
timeout 120 "$BUILD/test_style" || failed_suites=$((failed_suites + 1))
echo "== suite cookies"
timeout 120 "$BUILD/test_cookies" || failed_suites=$((failed_suites + 1))
echo "== suite url"
timeout 120 "$BUILD/test_url" || failed_suites=$((failed_suites + 1))
echo "== suite content_encoding"
timeout 120 "$BUILD/test_content_encoding" || failed_suites=$((failed_suites + 1))
echo "== suite media"
timeout 300 "$BUILD/test_media" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite mediacodec"
timeout 120 "$BUILD/test_mediacodec" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite media_android"
timeout 120 "$BUILD/test_media_android" || failed_suites=$((failed_suites + 1))
echo "== suite media_windows"
timeout 300 "$BUILD/test_media_windows" || failed_suites=$((failed_suites + 1))
echo "== suite linux_media"
timeout 300 "$BUILD/test_linux_media" || failed_suites=$((failed_suites + 1))
echo "== suite linux_http"
timeout 120 "$BUILD/test_linux_http" || failed_suites=$((failed_suites + 1))
echo "== suite websocket"
timeout 120 "$BUILD/test_websocket" || failed_suites=$((failed_suites + 1))
echo "== suite config"
timeout 120 "$BUILD/test_config" || failed_suites=$((failed_suites + 1))
echo "== suite session"
timeout 120 "$BUILD/test_session" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite forms"
timeout 120 "$BUILD/test_forms" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite selector"
timeout 120 "$BUILD/test_selector" "$FIXTURES" || failed_suites=$((failed_suites + 1))
echo "== suite macos_compile"
timeout 900 "$ROOT/tests/macos_compile.sh" || failed_suites=$((failed_suites + 1))
echo "== suite windows_compile"
timeout 900 "$ROOT/tests/windows_compile.sh" || failed_suites=$((failed_suites + 1))
# html5lib-tests (milestone 9): fail on regressions, not on the known failures listed in
# tests/html5lib-known/ (tests/html5lib.py --update rewrites those lists).
for corpus in tokenizer tree; do
    echo "== suite html5lib_$corpus"
    timeout 600 python3 "$ROOT/tests/html5lib.py" $corpus "$BUILD/html5lib_tool" "$ROOT/vendor/html5lib-tests" \
        "$ROOT/tests/html5lib-known/$corpus.txt" | grep -E "REGRESSION|regressions|newly passing|^suite" || failed_suites=$((failed_suites + 1))
done
for suite in $JS_SUITES; do
    echo "== suite $suite"
    timeout 120 "$BUILD/test_$suite" "$FIXTURES" || failed_suites=$((failed_suites + 1))
done
echo "== suite browser"
timeout 300 "$BUILD/test_browser" "$FIXTURES" "$ROOT/src/js/prelude.js" || failed_suites=$((failed_suites + 1))
echo "== suite js_websocket"
timeout 300 "$BUILD/test_js_websocket" "$FIXTURES" "$ROOT/src/js/prelude.js" "$ROOT/tests/ws_server.py" || failed_suites=$((failed_suites + 1))
echo "== suite media_element"
timeout 300 "$BUILD/test_media_element" "$FIXTURES" "$ROOT/src/js/prelude.js" || failed_suites=$((failed_suites + 1))
echo "== suite about"
timeout 300 "$BUILD/test_about" "$FIXTURES" "$ROOT/src/js/prelude.js" || failed_suites=$((failed_suites + 1))
timeout 300 "$BUILD/test_panels" "$FIXTURES" "$ROOT/src/js/prelude.js" || failed_suites=$((failed_suites + 1))
echo "== suite network"
timeout 300 "$BUILD/test_network" "$FIXTURES" "$ROOT/src/js/prelude.js" || failed_suites=$((failed_suites + 1))
echo "== suite chrome"
timeout 120 "$BUILD/test_chrome" || failed_suites=$((failed_suites + 1))

echo "(java: $(java -version 2>&1 | head -1))"
# The skin's own Java that needs no native library (ErrorReport, the request identity): plain
# JDK, so it runs under SANITIZE too. (#67: PageTest's and SessionTest's other cases moved to C
# with the code they tested: test_url, test_session, test_browser.)
rm -rf "$BUILD/java"
mkdir -p "$BUILD/java"
timeout 600 javac -encoding UTF-8 -d "$BUILD/java" "$ROOT/src/java/dev/meliksah/browser/Browser.java" \
    "$ROOT/src/java/dev/meliksah/browser/DisplayList.java" "$ROOT/src/java/dev/meliksah/browser/ErrorReport.java" "$ROOT/tests/ShellTest.java"
echo "== suite ShellTest"
timeout 120 java -cp "$BUILD/java" dev.meliksah.browser.ShellTest || failed_suites=$((failed_suites + 1))
# The Android skin's platform half (Browser.java + jni_browser.c) and what the skin receives
# (DisplayList), on the host JVM against the core. Not under SANITIZE: an ASan library inside
# the JVM needs the runtime preloaded, and the C suites above cover the same code under ASan.
if [ -n "$SANITIZE" ]; then
    echo "suite linux_smoke skipped: SANITIZE set (it builds and runs its own -O2 binary under Xvfb)"
    echo "suite DomTest skipped: SANITIZE set"
    echo "suite BrowserTest skipped: SANITIZE set"
    echo "suite raster_diff skipped: SANITIZE set (an -O2 host tool and the JVM; test_raster covers raster.c under ASan)"
    echo "suites failed $failed_suites"
    exit "$failed_suites"
fi
timeout 600 $CC -O1 -g -shared -fPIC $DEFINES $WARNINGS \
    -I"$QJS" -I"$ROOT/src/c" -I"$JAVA_HOME/include" -I"$JAVA_HOME/include/linux" \
    "$ROOT/src/c/jni_bridge.c" "$ROOT/src/c/jni_browser.c" $BROWSER $JS $CORE $QJS_OBJECTS -lm -lpthread -o "$BUILD/libbrowser.so"
timeout 600 javac -encoding UTF-8 -d "$BUILD/java" "$ROOT/src/java/dev/meliksah/browser/Browser.java" \
    "$ROOT/src/java/dev/meliksah/browser/DisplayList.java" "$ROOT/src/java/dev/meliksah/browser/JsEngine.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/DomTest.java" "$ROOT/tests/BrowserTest.java" "$ROOT/tests/WebSocketTest.java"
echo "== suite DomTest"
timeout 120 java -Djava.library.path="$BUILD" -cp "$BUILD/java" dev.meliksah.browser.DomTest "$FIXTURES" "$ROOT/src/js" || failed_suites=$((failed_suites + 1))
echo "== suite BrowserTest"
timeout 120 java -Djava.library.path="$BUILD" -cp "$BUILD/java" dev.meliksah.browser.BrowserTest "$ROOT/src/js" || failed_suites=$((failed_suites + 1))
# WebSocket on the Android skin (#196): Browser.java's socket threads over the JNI natives, against tests/ws_server.py.
echo "== suite WebSocketTest"
timeout 300 java -Djava.library.path="$BUILD" -cp "$BUILD/java" dev.meliksah.browser.WebSocketTest "$ROOT/src/js" "$ROOT/tests/ws_server.py" || failed_suites=$((failed_suites + 1))
# web-platform-tests (milestone 10): a fixed subset (tests/wpt/fast-subset.txt, a few
# hundred tests across the directories) against tests/wpt/fast-expected.json; fails on a
# test that passed and now fails, or fewer passing subtests, not on known failures.
# Needs the checkout scripts/wpt-checkout.sh makes; without it the suite is skipped, said so.
echo "== suite wpt_fast"
if [ -d "${WPT_ROOT:-$HOME/tools/wpt}/resources" ] && [ -f "$ROOT/tests/wpt/fast-expected.json" ]; then
    wpt_status=0
    timeout 900 "$ROOT/tests/wpt/wpt.sh" --list "$ROOT/tests/wpt/fast-subset.txt" --expect "$ROOT/tests/wpt/fast-expected.json" \
        > "$BUILD/wpt_fast.log" 2>&1 || wpt_status=$?
    grep -E "REGRESSION|^suite|Traceback|rror:" "$BUILD/wpt_fast.log"
    [ "$wpt_status" -eq 0 ] || failed_suites=$((failed_suites + 1))
else
    echo "suite wpt_fast skipped: no WPT checkout at ${WPT_ROOT:-$HOME/tools/wpt} (scripts/wpt-checkout.sh) or no tests/wpt/fast-expected.json"
fi
# Kagi's fetchStream (#75) against a local server that streams Kagi-shaped pieces, through
# Browser.java's network (the phone's) and the host platform's: Response.body must stream.
echo "== suite kagi_stream"
kagi_status=0
timeout 600 "$ROOT/tests/kagi_stream/check.sh" > "$BUILD/kagi_stream.log" 2>&1 || kagi_status=$?
grep -E ": (PASS|FAIL)|^  |rror" "$BUILD/kagi_stream.log" || true
echo "suite kagi_stream: passed $(grep -c ': PASS' "$BUILD/kagi_stream.log") failed $(grep -c ': FAIL' "$BUILD/kagi_stream.log") skipped 0"
[ "$kagi_status" -eq 0 ] || failed_suites=$((failed_suites + 1))
# raster.c against the Java2D reference painter (#70) on three fixtures at both sizes;
# tests/raster-diff.sh alone runs all eleven. Needs the reference painter's fonts.
echo "== suite raster_diff"
SITES="hackernews github kagi" timeout 900 "$ROOT/tests/raster-diff.sh" > "$BUILD/raster_diff.log" 2>&1 || failed_suites=$((failed_suites + 1))
grep -E " FAIL$|^suite|rror" "$BUILD/raster_diff.log" || true
# The Linux skin (#90) end to end under Xvfb: local http/https (gzip, chunked, keep-alive, a
# streamed fetch), example.com live (skipped when offline), tabs restored across a restart, an
# H.264 <video> through libavcodec. Builds out/browser-dev-linux first.
echo "== suite linux_smoke"
timeout 1200 "$ROOT/tests/linux_smoke/check.sh" > "$BUILD/linux_smoke.log" 2>&1 || failed_suites=$((failed_suites + 1))
grep -E ": (PASS|FAIL|SKIP)|^suite|^\(binary|rror" "$BUILD/linux_smoke.log" || true
echo "suites failed $failed_suites"
exit "$failed_suites"
