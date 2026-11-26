#!/usr/bin/env bash
# Builds the macOS probe on Linux: out/mac/BrowserProbe.app (universal arm64 + x86_64) and
# out/browser-mac-probe.zip. No Apple SDK, no Xcode, nothing downloaded: zig cc and the
# libSystem.tbd it ships are the whole toolchain (see src/platform/macos/probe.c for why the
# rest of the OS is reached through dlopen). Nothing here can run the result; the checks are
# static:
#
#   1. our libobjc prototypes and BOOL/NSInteger types against zig's copy of Apple's public
#      objc headers (compile-time asserts)
#   2. compile per arch with -Werror; the link fails on any import libSystem.tbd lacks
#   3. join the slices into a universal binary (scripts/macos-tool.py lipo: Linux has no lipo)
#   4. scripts/macos-tool.py check: load commands, minimum OS, dylibs, and the arm64 slice's
#      ad-hoc signature re-hashed page by page (the kernel kills unsigned arm64 code)
#   5. the bundle: Info.plist parses and names the executable
#   6. the zip, with Unix modes so the executable bit survives unzipping on the Mac
#
#   scripts/build-macos.sh        writes out/mac/ (wiped first) and out/browser-mac-probe.zip
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
source "$ROOT/scripts/zig-cache.sh"
ZIG=${ZIG:-$(command -v zig || echo "$HOME/tools/zig/zig")}
TOOL="python3 -I $ROOT/scripts/macos-tool.py"
SOURCE=$ROOT/src/platform/macos/probe.c
OUT=$ROOT/out/mac
APP=$OUT/BrowserProbe.app
# 11.0 is the first macOS with arm64; zig refuses an older arm64 target, and one minimum for
# both slices keeps LSMinimumSystemVersion honest.
MINIMUM_MACOS=11.0
CFLAGS=(-std=c11 -O2 -Wall -Wextra -Werror)
# -Wl,-S drops the debug map: stabs naming this machine's paths and zig cache objects, useless
# on the Mac and a reason two checkouts would build different bytes. Function names stay for
# crash reports. It has to be the linker: stripping afterwards would break the arm64 signature.
LDFLAGS=(-Wl,-S)

rm -rf "$OUT"
mkdir -p "$OUT/check" "$OUT/arm64" "$OUT/x86_64" "$APP/Contents/MacOS"

echo "== 1. libobjc declarations vs zig's objc headers"
sed -n '/^#define OBJC_FUNCTIONS(X)/,/^$/p' "$SOURCE" > "$OUT/check/objc_list.h"
cat > "$OUT/check/objc_check.c" <<'EOF'
// probe.c's OBJC_FUNCTIONS against Apple's public objc headers as zig ships them.
// objc_autoreleasePoolPush/Pop are not in the public headers; clang emits calls to them for
// @autoreleasepool, with these prototypes.
#include <objc/runtime.h>
#include <objc/message.h>
#include <objc/NSObjCRuntime.h>
#include "objc_list.h"
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *pool);
#define CHECK(ReturnType, name, parameters) \
    _Static_assert(__builtin_types_compatible_p(__typeof__(&name), ReturnType(*) parameters), #name " prototype differs");
OBJC_FUNCTIONS(CHECK)
#if defined(__aarch64__)
_Static_assert(__builtin_types_compatible_p(BOOL, bool), "arm64 BOOL is bool");
#else
_Static_assert(__builtin_types_compatible_p(BOOL, signed char), "x86_64 BOOL is signed char");
#endif
_Static_assert(__builtin_types_compatible_p(NSInteger, long), "NSInteger is long");
_Static_assert(__builtin_types_compatible_p(NSUInteger, unsigned long), "NSUInteger is unsigned long");
EOF
for target in aarch64 x86_64; do
    timeout 600 "$ZIG" cc -target "$target-macos.$MINIMUM_MACOS" "${CFLAGS[@]}" -c \
        -o "$OUT/check/objc_check-$target.o" "$OUT/check/objc_check.c"
    echo "$target: $(grep -c '^ *X(' "$OUT/check/objc_list.h") libobjc prototypes, BOOL, NSInteger, NSUInteger match"
done

echo "== 2. compile"
# The output is named as the bundle's executable: the linker writes that name into the arm64
# signature's identifier.
timeout 600 "$ZIG" cc -target "aarch64-macos.$MINIMUM_MACOS" "${CFLAGS[@]}" "${LDFLAGS[@]}" -o "$OUT/arm64/browser-probe" "$SOURCE"
timeout 600 "$ZIG" cc -target "x86_64-macos.$MINIMUM_MACOS" "${CFLAGS[@]}" "${LDFLAGS[@]}" -o "$OUT/x86_64/browser-probe" "$SOURCE"
ls -l "$OUT/arm64/browser-probe" "$OUT/x86_64/browser-probe"
if grep -a -q -e "$HOME" "$OUT/arm64/browser-probe" "$OUT/x86_64/browser-probe"; then
    echo "a binary still names $HOME" >&2
    exit 1
fi

echo "== 3. universal"
$TOOL lipo "$APP/Contents/MacOS/browser-probe" "$OUT/x86_64/browser-probe" "$OUT/arm64/browser-probe"

echo "== 4. Mach-O check"
$TOOL check "$OUT/arm64/browser-probe" --require-signature-for arm64
$TOOL check "$OUT/x86_64/browser-probe" --require-signature-for arm64
$TOOL check "$APP/Contents/MacOS/browser-probe" --require-signature-for arm64

echo "== 5. bundle"
cp "$ROOT/src/platform/macos/Info.plist" "$APP/Contents/Info.plist"
$TOOL plist "$APP/Contents/Info.plist"

echo "== 6. zip"
cp "$ROOT/reports/mac/run-checklist.md" "$OUT/RUN-CHECKLIST.md"
rm -f "$ROOT/out/browser-mac-probe.zip"
$TOOL zip "$ROOT/out/browser-mac-probe.zip" "$APP" "$OUT/RUN-CHECKLIST.md"
