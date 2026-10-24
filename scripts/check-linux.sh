#!/usr/bin/env bash
# Static checks on a Linux build (#90), beside the smoke suite's runs: what the binary is, what it
# needs from the system, what it carries. Prints "CHECK ok|FAIL <name>" per check and ends with
# "checks passed N failed N".
#   scripts/check-linux.sh [out/browser-<label>-linux]
set -uo pipefail
# grep -q reads a here-string, never a pipe: under pipefail an early grep -q exit can SIGPIPE the
# writer and fail a check that matched (m42's arm64 media imports failed once that way, #96).
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BINARY=${1:-$ROOT/out/browser-dev-linux}
passed=0
failed=0
result() {
    if [ "$1" = 0 ]; then
        passed=$((passed + 1)); echo "CHECK ok   $2"
    else
        failed=$((failed + 1)); echo "CHECK FAIL $2"
    fi
}
echo "binary: $BINARY ($(stat -c %s "$BINARY") bytes, sha256 $(sha256sum "$BINARY" | cut -d' ' -f1))"
header=$(readelf -h "$BINARY")
grep -q 'Class: *ELF64' <<< "$header" && grep -q 'Machine: *Advanced Micro Devices X86-64' <<< "$header"
result $? "ELF64 x86-64"
grep -qE 'Type: *(DYN|EXEC)' <<< "$header"
result $? "an executable ($(echo "$header" | awk -F: '/Type:/ {gsub(/^ +/, "", $2); print $2}'))"
# Only the system libraries the skin is written against (Debian package names in NOTES "#90");
# anything else would be a dependency nobody decided on.
needed=$(readelf -d "$BINARY" | awk -F'[][]' '/NEEDED/ {print $2}' | sort)
echo "needed: $(echo $needed)"
# (zig cc names glibc's loader as a NEEDED entry too; it is part of libc.)
unexpected=$(echo "$needed" | grep -vE '^(ld-linux-x86-64\.so\.2|lib(X11|Xext|ssl|crypto|freetype|fontconfig|asound|avcodec|swscale|swresample|avutil|z|m|c)\.so\.[0-9]+)$' || true)
[ -z "$unexpected" ]
result $? "needs only X11, Xext, OpenSSL, FreeType, fontconfig, ALSA, libavcodec/swscale/swresample/avutil, zlib, libm, libc${unexpected:+ (unexpected: $(echo $unexpected))}"
missing=$(ldd "$BINARY" 2>&1 | grep 'not found' || true)
[ -z "$missing" ]
result $? "every needed library resolves here${missing:+ ($missing)}"
newest_glibc=$(objdump -T "$BINARY" 2> /dev/null | grep -o 'GLIBC_[0-9.]*' | sort -V | tail -1)
echo "newest glibc symbol version used: ${newest_glibc:-none}"
[ -n "$newest_glibc" ]
result $? "glibc symbol versions readable (newest $newest_glibc; the binary runs on that glibc or later)"
! readelf -S "$BINARY" | grep -q ' \.symtab '
result $? "stripped (no .symtab)"
# The prelude and every module the core lists are embedded (nothing beside the binary).
modules=$(sed -n '/browser_prelude_modules\[BROWSER_PRELUDE_MODULE_COUNT\] = {/,/};/p' "$ROOT/src/c/browser.c" | grep -o '"[a-z]*"' | tr -d '"')
missing=""
for module in prelude $modules; do
    grep -q "{\"$module\", file_" "$ROOT/out/linux/embedded_js.c" || missing="$missing $module"
done
echo "modules listed: $(echo $modules | wc -w); missing from the embedded JS:${missing:- none}"
[ -n "$modules" ] && [ -z "$missing" ]
result $? "prelude and modules embedded"
help=$(timeout 10 "$BINARY" --help 2>&1)
[ $? -eq 0 ] && grep -q '^usage: browser' <<< "$help"
result $? "--help answers without a display"
no_display=$(env -u DISPLAY timeout 10 "$BINARY" 2>&1)
status=$?
[ $status -eq 1 ] && grep -q 'cannot open the X display' <<< "$no_display"
result $? "no display: exit 1 with the reason (status $status)"
echo "checks passed $passed failed $failed"
[ "$failed" = 0 ]
