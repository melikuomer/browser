#!/usr/bin/env bash
# Two fuzzers under ASan+UBSan (gcc; zig cc ignores -fsanitize=address), each for the
# given time: fuzz_html (tokenizer + tree builder + layout on random input; a crash leaves
# out/fuzz/fuzz-crash.bin, a hang fuzz-hang.bin) then fuzz_js (random JS DOM call
# sequences, listeners, timers, taps and navigations on random pages; out/fuzz/
# fuzz-js-crash.txt / fuzz-js-hang.txt hold the page and program).
#   tests/fuzz.sh [seconds] [seed]      defaults: 60 s each, seed from the clock (printed)
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SECONDS_TO_RUN=${1:-60}
SEED=${2:-$(date +%s)}
BUILD=$ROOT/out/fuzz
mkdir -p "$BUILD"
rm -f "$BUILD/fuzz-css-crash.css" "$BUILD/fuzz-image-crash.bin" "$BUILD/fuzz-crash.bin" "$BUILD/fuzz-hang.bin" "$BUILD/fuzz-js-crash.txt" "$BUILD/fuzz-js-hang.txt"
CC=${HOST_CC:-/usr/bin/gcc}
echo "(fuzz cc: $($CC --version | head -1))"
timeout 600 $CC -std=c11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$ROOT/src/c" \
    "$ROOT/tests/fuzz_html.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/html_tree.c" "$ROOT/src/c/dom.c" "$ROOT/src/c/layout.c" "$ROOT/src/c/form.c" "$ROOT/src/c/image.c" "$ROOT/src/c/selector.c" "$ROOT/src/c/css.c" "$ROOT/src/c/style.c" \
    -lm -o "$BUILD/fuzz_html"
# halt_on_error is the default for ASan; UBSan aborts because of -fno-sanitize-recover.
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 timeout $((SECONDS_TO_RUN + 120)) \
    "$BUILD/fuzz_html" "$SECONDS_TO_RUN" "$SEED" "$ROOT/tests/fixtures" "$BUILD"
# CSS parsing: fragment soup and mutated sheets.
timeout 600 $CC -std=gnu11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$ROOT/src/c" \
    "$ROOT/tests/fuzz_css.c" "$ROOT/src/c/css.c" "$ROOT/src/c/selector.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/dom.c" "$ROOT/src/c/form.c" \
    "$ROOT/src/c/image.c" "$ROOT/src/c/html_tree.c" "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/style.c" -lm -o "$BUILD/fuzz_css"
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 timeout $((SECONDS_TO_RUN + 120)) "$BUILD/fuzz_css" "$SECONDS_TO_RUN" "$SEED" "$BUILD"
# Image decoding: mutated fixtures through image_decode (stb inside).
timeout 600 $CC -std=gnu11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$ROOT/src/c" \
    "$ROOT/tests/fuzz_image.c" "$ROOT/src/c/image.c" "$ROOT/src/c/dom.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/html_tree.c" \
    "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/selector.c" "$ROOT/src/c/css.c" "$ROOT/src/c/style.c" "$ROOT/src/c/form.c" "$ROOT/src/c/layout.c" -lm -o "$BUILD/fuzz_image"
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 timeout $((SECONDS_TO_RUN + 120)) \
    "$BUILD/fuzz_image" "$SECONDS_TO_RUN" "$SEED" "$ROOT/tests/fixtures" "$BUILD"
# QuickJS under the same sanitizers (only rebuilt when the vendored sources change). Under
# ASan QuickJS-ng sends every allocation to the page arena's JSMallocFunctions, so the
# arena sees the full allocation traffic here.
QJS=$ROOT/vendor/quickjs-ng
for name in quickjs libregexp libunicode dtoa; do
    if [ ! -f "$BUILD/$name.o" ] || [ "$QJS/$name.c" -nt "$BUILD/$name.o" ]; then
        timeout 600 $CC -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
            -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -w -c "$QJS/$name.c" -o "$BUILD/$name.o"
    fi
done
timeout 600 $CC -std=gnu11 -D_GNU_SOURCE -DQUICKJS_NG_BUILD -funsigned-char -O1 -g -fsanitize=address,undefined \
    -fno-sanitize-recover=undefined -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" \
    "$ROOT/tests/fuzz_js.c" "$ROOT/src/c/arena.c" "$ROOT/src/c/js_seam.c" "$ROOT/src/c/js_dom.c" "$ROOT/src/c/js_web.c" "$ROOT/src/c/js_worker.c" "$ROOT/src/c/webcrypto.c" "$ROOT/src/c/cookie.c" "$ROOT/src/c/script_cache.c" "$ROOT/src/c/media.c" "$ROOT/src/c/media_mp4.c" "$ROOT/src/c/media_webm.c" "$ROOT/src/c/media_player.c" "$ROOT/src/c/media_fake.c" "$ROOT/src/c/error_log.c" "$ROOT/src/c/selector.c" \
    "$ROOT/src/c/html_tokenizer.c" "$ROOT/src/c/html_tree.c" "$ROOT/src/c/dom.c" "$ROOT/src/c/layout.c" "$ROOT/src/c/form.c" "$ROOT/src/c/image.c" "$ROOT/src/c/css.c" "$ROOT/src/c/style.c" \
    "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/fuzz_js"
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 timeout $((SECONDS_TO_RUN + 120)) \
    "$BUILD/fuzz_js" "$SECONDS_TO_RUN" "$SEED" "$ROOT/tests/fixtures" "$BUILD"
# The demuxers (#89): mutated media fixtures through both readers, mp4 then webm.
timeout 600 $CC -std=gnu11 -D_GNU_SOURCE -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -fno-omit-frame-pointer -Wall -Wextra -Werror -I"$ROOT/src/c" \
    "$ROOT/tests/fuzz_media.c" "$ROOT/src/c/media.c" "$ROOT/src/c/media_mp4.c" "$ROOT/src/c/media_webm.c" -lm -o "$BUILD/fuzz_media"
for format in mp4 webm mp3; do
    ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 timeout $((SECONDS_TO_RUN + 120)) \
        "$BUILD/fuzz_media" "$SECONDS_TO_RUN" "$SEED" "$ROOT/tests/fixtures" "$BUILD" "$format"
done
