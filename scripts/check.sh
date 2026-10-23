#!/usr/bin/env bash
# Static checks on out/browser-m25.apk, standing in for a device run (the shared emulator
# is off limits unless something cannot be checked any other way). Each check prints
# "CHECK ok|FAIL <name>" and the script ends with "checks passed N failed N".
#   scripts/check.sh [apk]
set -uo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
APK=${1:-$ROOT/out/browser-m25.apk}
BUILD_TOOLS=$ANDROID_HOME/build-tools/36.0.0
NDK=$ANDROID_HOME/ndk/30.0.16248370
LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
SYSROOT=$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib
MIN_SDK=26
passed=0
failed=0
result() {
    if [ "$1" = 0 ]; then
        passed=$((passed + 1)); echo "CHECK ok   $2"
    else
        failed=$((failed + 1)); echo "CHECK FAIL $2"
    fi
}

echo "apk: $APK ($(stat -c %s "$APK") bytes, sha256 $(sha256sum "$APK" | cut -d' ' -f1))"

timeout 120 "$BUILD_TOOLS/apksigner" verify --verbose --print-certs "$APK" > /tmp/browser-check-apksigner.txt 2>&1
status=$?
cat /tmp/browser-check-apksigner.txt
result "$status" "apksigner verify"
grep -q 'Verified using v2 scheme (APK Signature Scheme v2): true' /tmp/browser-check-apksigner.txt
result $? "signed with APK Signature Scheme v2"

timeout 120 "$BUILD_TOOLS/zipalign" -c -P 16 -v 4 "$APK" > /tmp/browser-check-zipalign.txt 2>&1
status=$?
grep -E 'lib/|classes.dex|Verification' /tmp/browser-check-zipalign.txt
result "$status" "zipalign -c -P 16 4"

# Stored, not deflated: extractNativeLibs=false needs the .so mmap-able from the APK.
unzip -v "$APK" | awk '/lib\/.*\.so$/ {print; if ($2 != "Stored") bad = 1} END {exit bad}'
result $? "native libraries stored uncompressed"

badging=$(timeout 120 "$BUILD_TOOLS/aapt2" dump badging "$APK" 2>&1)
echo "$badging" | grep -E "^(package|sdkVersion|minSdkVersion|targetSdkVersion|launchable-activity|native-code|uses-permission)"
echo "$badging" | grep -q "^package: name='dev.meliksah.browser'"
result $? "package dev.meliksah.browser"
echo "$badging" | grep -qE "^(sdkVersion|minSdkVersion):'26'"
result $? "minSdk 26"
echo "$badging" | grep -q "^targetSdkVersion:'36'"
result $? "targetSdk 36"
echo "$badging" | grep -q "^launchable-activity: name='dev.meliksah.browser.MainActivity'"
result $? "launcher activity dev.meliksah.browser.MainActivity"
echo "$badging" | grep -q "^native-code: 'arm64-v8a' 'x86_64'"
result $? "native-code arm64-v8a x86_64"
echo "$badging" | grep -q "uses-permission: name='android.permission.INTERNET'"
result $? "INTERNET permission"

# The prelude and every module the skin reads (Browser.PRELUDE_MODULES) are in the assets: a
# missing one fails browser_create on the phone only (the host suites read src/js), e.g. a new
# module (streams.js, #75) added to the list but not packaged.
modules=$(sed -n '/PRELUDE_MODULES = {/,/};/p' "$ROOT/src/java/dev/meliksah/browser/Browser.java" | grep -o '"[a-z]*"' | tr -d '"')
listing=$(unzip -l "$APK")
missing_modules=""
for module in prelude $modules; do
    echo "$listing" | grep -q " assets/$module.js$" || missing_modules="$missing_modules $module"
done
echo "prelude modules listed: $(echo $modules | wc -w); missing from assets:${missing_modules:- none}"
[ -n "$modules" ] && [ -z "$missing_modules" ]
result $? "prelude and its modules in assets"

# The natives every app class declares (JsEngine and Dom today), from the dex, so a renamed
# Java method without a matching C function is caught here instead of as an
# UnsatisfiedLinkError at launch. Method names here have no '_', so no JNI escaping needed.
work=$(mktemp -d)
unzip -q -o "$APK" classes.dex 'lib/*' -d "$work"
expected_natives=$(timeout 120 "$BUILD_TOOLS/dexdump" -d "$work/classes.dex" 2>/dev/null \
    | awk '/Class descriptor/ {class = $4; gsub(/\x27/, "", class); sub(/^L/, "", class); sub(/;$/, "", class); gsub(/\//, "_", class)}
           /name *:/ {name = $3} /access *:.*NATIVE/ {gsub(/\x27/, "", name); print "Java_" class "_" name}' \
    | grep '^Java_dev_meliksah_browser_' | sort -u)
echo "natives declared in dex: $(echo "$expected_natives" | wc -l)"

for abi in arm64-v8a x86_64; do
    so=$work/lib/$abi/libbrowser.so
    case $abi in
        arm64-v8a) machine=AArch64; libdir=$SYSROOT/aarch64-linux-android/$MIN_SDK ;;
        x86_64)    machine=X86-64; libdir=$SYSROOT/x86_64-linux-android/$MIN_SDK ;;
    esac
    echo "-- $abi: $(stat -c %s "$so") bytes"
    # Captured first: grep -q exits early and pipefail would count readelf's SIGPIPE.
    header=$(timeout 60 "$LLVM/llvm-readelf" -h "$so")
    echo "$header" | grep "Machine:"
    echo "$header" | grep -q "Machine:.*$machine"
    result $? "$abi: ELF machine $machine"
    timeout 60 "$LLVM/llvm-readelf" -d "$so" | grep -E 'NEEDED|SONAME|FLAGS'
    needed=$(timeout 60 "$LLVM/llvm-readelf" -d "$so" | sed -n 's/.*Shared library: \[\(.*\)\]/\1/p')
    # Every LOAD segment aligned to 16 KB (0x4000) or more.
    alignments=$(timeout 60 "$LLVM/llvm-readelf" -lW "$so" | awk '$1 == "LOAD" {print $NF}')
    echo "LOAD alignments:" $alignments
    small=0
    for alignment in $alignments; do
        [ $((alignment)) -ge 16384 ] || small=1
    done
    [ -n "$alignments" ] && [ "$small" = 0 ]
    result $? "$abi: LOAD segments 16 KB aligned"
    # Undefined dynamic symbols must each be defined by a NEEDED library at API 26 (the NDK
    # stub libraries list exactly what that API level's platform exports).
    undefined=$(timeout 60 "$LLVM/llvm-readelf" --dyn-syms -W "$so" | awk '$7 == "UND" && $8 != "" {sub(/@.*/, "", $8); print $8}' | sort -u)
    provided=$(for library in $needed; do timeout 60 "$LLVM/llvm-readelf" --dyn-syms -W "$libdir/${library%.so}.so" 2>/dev/null | awk '$7 != "UND" {sub(/@.*/, "", $8); print $8}'; done | sort -u)
    missing=$(comm -23 <(echo "$undefined") <(echo "$provided"))
    echo "undefined symbols: $(echo "$undefined" | wc -l), unresolved against NEEDED at API $MIN_SDK: $(echo -n "$missing" | grep -c . )"
    [ -n "$missing" ] && echo "$missing"
    [ -z "$missing" ]
    result $? "$abi: no missing symbols"
    exported=$(timeout 60 "$LLVM/llvm-readelf" --dyn-syms -W "$so" | awk '$7 != "UND" && $8 ~ /^Java_/ {print $8}' | sort -u)
    echo "exported Java_ symbols: $(echo "$exported" | wc -l)"
    [ "$exported" = "$expected_natives" ]
    result $? "$abi: exported JNI symbols match the natives in the dex"
done
rm -rf "$work"
echo "checks passed $passed failed $failed"
[ "$failed" = 0 ]
