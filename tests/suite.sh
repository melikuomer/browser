#!/usr/bin/env bash
# One or more host suites without the rest of tests/run.sh (same flags):
#   tests/suite.sh layout style      (C core suites: layout style css selector forms html_tree)
#   tests/suite.sh web_globals       (JS suites link QuickJS from tests/run.sh's objects)
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/out/host
QJS=$ROOT/vendor/quickjs-ng
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
C=$ROOT/src/c
CORE="$C/arena.c $C/html_tokenizer.c $C/html_tree.c $C/dom.c $C/layout.c $C/selector.c $C/form.c $C/image.c $C/css.c $C/style.c"
JS="$C/js_seam.c $C/js_dom.c $C/js_web.c $C/error_log.c $C/cookie.c $C/script_cache.c"
failed=0
for suite in "$@"; do
    case $suite in
    js_*|images|web_globals|error_log)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$QJS" -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $JS $CORE \
            "$BUILD/quickjs.o" "$BUILD/libregexp.o" "$BUILD/libunicode.o" "$BUILD/dtoa.o" -lm -lpthread -o "$BUILD/test_$suite" ;;
    layout)
        # Linked like tests/run.sh does: the suite fails mallocs on purpose through --wrap.
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $CORE -lm -Wl,--wrap=malloc -o "$BUILD/test_$suite" ;;
    *)
        timeout 600 cc -O1 -g $DEFINES -Wall -Wextra -Werror -I"$C" -I"$ROOT/tests" "$ROOT/tests/test_$suite.c" $CORE -lm -o "$BUILD/test_$suite" ;;
    esac
    echo "== suite $suite"
    (cd "$ROOT" && timeout 120 "$BUILD/test_$suite" "$ROOT/tests/fixtures") || failed=$((failed + 1))
done
echo "suites failed $failed"
[ "$failed" -eq 0 ]
