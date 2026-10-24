#!/usr/bin/env bash
# The core stays portable to the macOS skin (#71): every src/c file but the JNI ones (jni_*.c,
# Android and the host JVM only) and the phone's media platform (media_android.c: the NDK's) compiled for aarch64-macos 11.0, what the skin targets, against
# zig's bundled macOS libc headers, warnings as errors. Compile only: there is no SDK here, so
# nothing links or runs; a Linux-only header or struct field (sys/syscall.h, st_mtim) is what
# this catches. tests/run.sh runs it.
#   tests/macos_compile.sh            objects in out/macos-check/
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ZIG=${ZIG:-$HOME/tools/zig/zig}
OUT=$ROOT/out/macos-check
mkdir -p "$OUT"
passed=0
failed=0
for source in "$ROOT"/src/c/*.c; do
    name=$(basename "$source" .c)
    case $name in jni_* | media_android) continue ;; esac
    if timeout 300 "$ZIG" cc -target aarch64-macos.11.0 -c -O0 -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror \
        -I"$ROOT/vendor/quickjs-ng" -I"$ROOT/src/c" "$source" -o "$OUT/$name.o"; then
        passed=$((passed + 1))
    else
        echo "FAIL $name.c"
        failed=$((failed + 1))
    fi
done
echo "suite macos_compile: passed $passed failed $failed skipped 0"
[ "$failed" -eq 0 ]
