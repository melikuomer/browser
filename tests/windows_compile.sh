#!/usr/bin/env bash
# The core and the Win32 skin stay buildable for Windows (#68): every src/c file but the JNI
# ones and media_android.c (the NDK's), and every src/win32 file, compiled for x86_64-windows-gnu against zig's mingw-w64
# headers, warnings as errors. Compile only (scripts/build-windows.sh links the exe): a POSIX-
# only call that crept into the core (fsync, mkdir with a mode, memmem, sigaction) is what this
# catches. tests/run.sh runs it.
#   tests/windows_compile.sh          objects in out/windows-check/
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
ZIG=${ZIG:-$HOME/tools/zig/zig}
OUT=$ROOT/out/windows-check
mkdir -p "$OUT"
passed=0
failed=0
for source in "$ROOT"/src/c/*.c "$ROOT"/src/win32/*.c; do
    name=$(basename "$source" .c)
    case $name in jni_* | media_android) continue ;; esac
    if timeout 300 "$ZIG" cc -target x86_64-windows-gnu -c -O0 -DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror \
        -I"$ROOT/vendor/quickjs-ng" -I"$ROOT/src/c" -I"$ROOT/src/win32" "$source" -o "$OUT/$name.o"; then
        passed=$((passed + 1))
    else
        echo "FAIL $name.c"
        failed=$((failed + 1))
    fi
done
echo "suite windows_compile: passed $passed failed $failed skipped 0"
[ "$failed" -eq 0 ]
