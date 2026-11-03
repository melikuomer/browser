#!/usr/bin/env bash
# Builds the host probe (tests/probe_page.c) with LAYOUT_TRACE: every box drawn past that x
# is printed to stderr with its tag, id and class. Needs tests/run.sh's QuickJS objects.
#   tests/probe.sh [trace px, default 420]  ->  out/host/probe_page
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/out/host
C=$ROOT/src/c
timeout 600 cc -O1 -g -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -DLAYOUT_TRACE="${1:-420}" \
    -I"$ROOT/vendor/quickjs-ng" -I"$C" -I"$ROOT/tests" \
    "$ROOT/tests/probe_page.c" "$C/js_seam.c" "$C/js_dom.c" "$C/js_web.c" "$C/js_worker.c" "$C/webcrypto.c" "$C/error_log.c" "$C/cookie.c" "$C/script_cache.c" "$C/media.c" "$C/media_mp4.c" "$C/media_webm.c" "$C/media_player.c" "$C/media_fake.c" \
    "$C/arena.c" "$C/html_tokenizer.c" "$C/html_tree.c" "$C/dom.c" "$C/layout.c" "$C/selector.c" "$C/form.c" "$C/image.c" \
    "$C/css.c" "$C/style.c" "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread \
    -o "$BUILD/probe_page"
