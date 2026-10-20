#!/usr/bin/env bash
# Builds out/browser-m10.apk without Gradle (a Gradle daemon does not fit next to the other
# jobs on this 4 GB VM). The steps are the ones Gradle would run, in order:
#   NDK clang  -> lib/<abi>/libbrowser.so  (QuickJS-ng + src/c), per ABI
#   javac + d8 -> classes.dex
#   aapt2 link -> manifest + resources table; zip adds dex and .so; zipalign; apksigner
#
#   scripts/build.sh           incremental (QuickJS objects are reused when unchanged)
#   scripts/build.sh --clean   rm -rf out/ first
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out
if [ "${1:-}" = "--clean" ]; then
    rm -rf "$OUT"
fi

BUILD_TOOLS=$ANDROID_HOME/build-tools/36.0.0
ANDROID_JAR=$ANDROID_HOME/platforms/android-36/android.jar
NDK=$ANDROID_HOME/ndk/30.0.16248370
LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
MIN_SDK=26
TARGET_SDK=36
APK=$OUT/browser-m10.apk
QJS=$ROOT/vendor/quickjs-ng
# Same defines as the host tests (tests/run.sh) so both build the same QuickJS.
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
# -fvisibility=hidden: only the JNIEXPORT functions leave the .so; everything else can be
# dropped by --gc-sections. max-page-size=16384: Android 15+ devices with 16 KB pages
# refuse to load libraries aligned for 4 KB.
CFLAGS="-O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections $DEFINES"
LDFLAGS="-shared -Wl,--gc-sections -Wl,--no-undefined -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1"

step() { printf '== %s\n' "$*" >&2; }

for abi in arm64-v8a x86_64; do
    case $abi in
        arm64-v8a) triple=aarch64-linux-android$MIN_SDK ;;
        x86_64)    triple=x86_64-linux-android$MIN_SDK ;;
    esac
    objects=$OUT/obj/$abi
    mkdir -p "$objects" "$OUT/apk/lib/$abi"
    for name in quickjs libregexp libunicode dtoa; do
        if [ ! -f "$objects/$name.o" ] || [ "$QJS/$name.c" -nt "$objects/$name.o" ]; then
            step "$abi: compile vendor/quickjs-ng/$name.c"
            timeout 600 "$LLVM/clang" --target="$triple" $CFLAGS -w -c "$QJS/$name.c" -o "$objects/$name.o"
        fi
    done
    step "$abi: compile src/c and link libbrowser.so"
    for name in arena error_log cookie js_seam js_dom js_web selector css style jni_bridge html_tokenizer html_tree dom layout form image; do
        timeout 600 "$LLVM/clang" --target="$triple" $CFLAGS -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" \
            -c "$ROOT/src/c/$name.c" -o "$objects/$name.o"
    done
    timeout 600 "$LLVM/clang" --target="$triple" $LDFLAGS \
        "$objects/arena.o" "$objects/error_log.o" "$objects/cookie.o" "$objects/css.o" "$objects/style.o" "$objects/js_seam.o" "$objects/js_dom.o" "$objects/js_web.o" "$objects/selector.o" "$objects/jni_bridge.o" \
        "$objects/html_tokenizer.o" "$objects/html_tree.o" "$objects/dom.o" "$objects/layout.o" "$objects/form.o" "$objects/image.o" \
        "$objects/quickjs.o" "$objects/libregexp.o" "$objects/libunicode.o" "$objects/dtoa.o" \
        -lm -o "$objects/libbrowser.so"
    # The unstripped copy stays in out/obj for symbolizing native crashes.
    timeout 120 "$LLVM/llvm-strip" --strip-unneeded "$objects/libbrowser.so" -o "$OUT/apk/lib/$abi/libbrowser.so"
done

step "javac"
rm -rf "$OUT/classes" "$OUT/dex"
mkdir -p "$OUT/classes" "$OUT/dex"
find "$ROOT/src/java" -name '*.java' > "$OUT/java-sources.txt"
timeout 600 javac --release 11 -Xlint:-options -encoding UTF-8 -classpath "$ANDROID_JAR" -d "$OUT/classes" @"$OUT/java-sources.txt"

step "d8"
find "$OUT/classes" -name '*.class' > "$OUT/class-files.txt"
timeout 600 "$BUILD_TOOLS/d8" --debug --min-api "$MIN_SDK" --lib "$ANDROID_JAR" --output "$OUT/dex" @"$OUT/class-files.txt"

step "aapt2 link"
timeout 600 "$BUILD_TOOLS/aapt2" link \
    --manifest "$ROOT/src/android/AndroidManifest.xml" \
    -I "$ANDROID_JAR" \
    --min-sdk-version "$MIN_SDK" --target-sdk-version "$TARGET_SDK" \
    --version-code 18 --version-name 0.10.0-m10 \
    -A "$ROOT/src/js" -A "$ROOT/src/assets" \
    -o "$OUT/unaligned.apk"

step "add dex and native libraries"
cp "$OUT/dex/classes.dex" "$OUT/apk/classes.dex"
# -0 (stored) for the .so: extractNativeLibs=false needs them uncompressed so the loader
# can mmap them straight out of the APK.
(cd "$OUT/apk" && timeout 120 zip -q -X "$OUT/unaligned.apk" classes.dex)
(cd "$OUT/apk" && timeout 120 zip -q -X -0 "$OUT/unaligned.apk" lib/arm64-v8a/libbrowser.so lib/x86_64/libbrowser.so)

step "zipalign (16 KB for .so) and sign with the debug key"
timeout 120 "$BUILD_TOOLS/zipalign" -f -P 16 4 "$OUT/unaligned.apk" "$OUT/aligned.apk"
timeout 120 "$BUILD_TOOLS/apksigner" sign \
    --ks "$HOME/.android/debug.keystore" --ks-pass pass:android --key-pass pass:android --ks-key-alias androiddebugkey \
    --out "$APK" "$OUT/aligned.apk"
rm -f "$OUT/unaligned.apk" "$OUT/aligned.apk" "$APK.idsig"
ls -l "$APK"
