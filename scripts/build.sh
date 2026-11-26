#!/usr/bin/env bash
# Builds out/browser-<commit12>.apk without Gradle (a Gradle daemon does not fit next to the other
# jobs on this 4 GB VM). <commit12> is `git rev-parse --short=12 HEAD`, the same name the exe and the
# Linux binary of that release get (owner, 2026-10-28; it replaced the m<N> build-order numbers and,
# the same day, a name taken from the APK's own sha256). A tree that differs from HEAD under src,
# vendor or scripts is refused (scripts/release-name.sh); --dev builds such a tree as
# out/browser-dev.apk, never handed over. The steps are the ones Gradle would run, in order:
#   NDK clang  -> lib/<abi>/libbrowser.so  (QuickJS-ng + src/c), per ABI
#   javac + d8 -> classes.dex
#   aapt2 link -> manifest + resources table; zip adds dex and .so; zipalign; apksigner
#
#   scripts/build.sh           incremental (QuickJS objects are reused when unchanged)
#   scripts/build.sh --clean   rm -rf out/ first
#   scripts/build.sh --dev     out/browser-dev.apk from the working tree, committed or not
#   scripts/build.sh --variant timing    out/browser-<commit12>-timing.apk: -DBROWSER_TIMING, the exported
#                                        error log carries the js/bindings/style/layout split
#   scripts/build.sh --variant pgo-gen   out/browser-<commit12>-pgo-gen.apk: -fprofile-instr-generate; opens
#                                        scripts/pgo-training.txt as tabs on first start; the error
#                                        log export shares browser-<source id>.profraw with the log
#   scripts/build.sh --pgo-use out/pgo/<id>.profdata   out/browser-<commit12>-pgo.apk, built with that
#                                        profile; refused unless <file>.source-id (scripts/pgo-merge.sh
#                                        writes it) names these sources
# The two measurement variants are debug-only builds for one owner run, never the app.
# versionName carries the commit too. Android refuses an install whose versionCode is lower than the
# installed one: VERSION_CODE below goes up by one for every APK handed to the owner (it is the
# only build counter left). A measurement variant keeps the same versionCode, so either installs
# over the other.
set -euo pipefail
# The build VM keeps its toolchains under ~/tools; anywhere else they are expected on PATH.
if [ -f "$HOME/tools/env.sh" ]; then source "$HOME/tools/env.sh"; fi
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$ROOT/out
VARIANT=
PGO_USE=
DEV=
CLEAN=
while [ $# -gt 0 ]; do
    case $1 in
        --clean) CLEAN=1 ;;
        --variant) VARIANT=$2; shift ;;
        --pgo-use) PGO_USE=$2; shift ;;
        --dev) DEV=1 ;;
        *) echo "unknown argument $1" >&2; exit 2 ;;
    esac
    shift
done
case $VARIANT in
    ""|timing|pgo-gen) ;;
    *) echo "unknown variant $VARIANT (timing, pgo-gen)" >&2; exit 2 ;;
esac
if [ -n "$VARIANT" ] && [ -n "$PGO_USE" ]; then
    echo "--variant and --pgo-use do not combine" >&2
    exit 2
fi

BUILD_TOOLS=$ANDROID_HOME/build-tools/36.0.0
ANDROID_JAR=$ANDROID_HOME/platforms/android-36/android.jar
NDK=$ANDROID_HOME/ndk/30.0.16248370
LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
MIN_SDK=26
TARGET_SDK=36
# The last APK handed over was m58 with versionCode 46.
VERSION_CODE=48
source "$ROOT/scripts/release-name.sh"
if [ -n "$DEV" ]; then
    COMMIT=$(git -C "$ROOT" rev-parse --short=12 HEAD)$(git -C "$ROOT" diff --quiet HEAD -- src vendor scripts || echo -dirty)
else
    COMMIT=$(release_commit)
fi
# After the refusal above, so a refused build has deleted nothing.
if [ -n "$CLEAN" ]; then
    rm -rf "$OUT"
fi
VERSION_NAME=0.$VERSION_CODE.0-$COMMIT
SUFFIX=
QJS=$ROOT/vendor/quickjs-ng
# Same defines as the host tests (tests/run.sh) so both build the same QuickJS.
DEFINES="-DQUICKJS_NG_BUILD -D_GNU_SOURCE -funsigned-char"
# -fvisibility=hidden: only the JNIEXPORT functions leave the .so; everything else can be
# dropped by --gc-sections. max-page-size=16384: Android 15+ devices with 16 KB pages
# refuse to load libraries aligned for 4 KB.
CFLAGS="-O2 -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections $DEFINES"
LDFLAGS="-shared -Wl,--gc-sections -Wl,--no-undefined -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1"
# The sources a profile describes: the C the engine is built from and the flags above. A
# profile gathered from other sources is refused by --pgo-use (clang would only warn).
SOURCE_ID=$( (cat "$QJS"/*.c "$QJS"/*.h "$ROOT"/src/c/*.c "$ROOT"/src/c/*.h; echo "$CFLAGS") | sha256sum | cut -c1-16)
# The bytecode cache (src/c/script_cache.c) never reads files written by other sources: a
# QuickJS change can change the bytecode format, and a src/c change is cheap to be safe about.
CFLAGS="$CFLAGS -DBROWSER_ENGINE_ID=\"$SOURCE_ID\""
OBJ=$OUT/obj
EXTRA_ASSETS=
if [ -n "$VARIANT" ]; then
    SUFFIX=-$VARIANT
    VERSION_NAME=$VERSION_NAME-$VARIANT
    OBJ=$OUT/obj-$VARIANT
fi
case $VARIANT in
    timing)
        CFLAGS="$CFLAGS -DBROWSER_TIMING -DBROWSER_VARIANT=\"timing\"" ;;
    pgo-gen)
        CFLAGS="$CFLAGS -fprofile-instr-generate -DBROWSER_PGO_GEN -DBROWSER_VARIANT=\"pgo-gen\" -DBROWSER_SOURCE_ID=\"$SOURCE_ID\""
        LDFLAGS="$LDFLAGS -fprofile-instr-generate"
        EXTRA_ASSETS=$OUT/variant-assets
        mkdir -p "$EXTRA_ASSETS"
        cp "$ROOT/scripts/pgo-training.txt" "$EXTRA_ASSETS/pgo-training.txt" ;;
esac
if [ -n "$PGO_USE" ]; then
    if [ ! -f "$PGO_USE" ] || [ "$(cat "$PGO_USE.source-id" 2>/dev/null)" != "$SOURCE_ID" ]; then
        echo "refusing $PGO_USE: it was gathered from sources $(cat "$PGO_USE.source-id" 2>/dev/null || echo '(unknown)'), these are $SOURCE_ID" >&2
        exit 3
    fi
    SUFFIX=-pgo
    VERSION_NAME=$VERSION_NAME-pgo
    OBJ=$OUT/obj-pgo
    rm -rf "$OBJ"  # the profile is an input the timestamps below cannot see
    CFLAGS="$CFLAGS -fprofile-instr-use=$PGO_USE -Werror=profile-instr-out-of-date -Wno-profile-instr-unprofiled"
fi
echo "sources $SOURCE_ID${VARIANT:+, variant $VARIANT}${PGO_USE:+, profile $PGO_USE}" >&2

step() { printf '== %s\n' "$*" >&2; }

for abi in arm64-v8a x86_64; do
    case $abi in
        arm64-v8a) triple=aarch64-linux-android$MIN_SDK ;;
        x86_64)    triple=x86_64-linux-android$MIN_SDK ;;
    esac
    objects=$OBJ/$abi
    mkdir -p "$objects" "$OUT/apk/lib/$abi"
    for name in quickjs libregexp libunicode dtoa; do
        if [ ! -f "$objects/$name.o" ] || [ "$QJS/$name.c" -nt "$objects/$name.o" ]; then
            step "$abi: compile vendor/quickjs-ng/$name.c"
            timeout 600 "$LLVM/clang" --target="$triple" $CFLAGS -w -c "$QJS/$name.c" -o "$objects/$name.o"
        fi
    done
    step "$abi: compile src/c and link libbrowser.so"
    # The C core (#67: browser*.c and what it uses) and the two JNI faces: jni_browser.c is the
    # skin's, jni_bridge.c the error log, build info and the host tools' lower-level calls.
    # media_android.c is the phone's decoders and sink (#91): libmediandk, libaaudio, libandroid
    # (ANativeWindow), all in the NDK's API 26 stubs; later APIs are found with dlsym.
    C_NAMES="arena error_log cookie script_cache media media_mp4 media_webm media_player media_fake mediacodec_config media_android js_seam js_dom js_web js_worker webcrypto selector css style jni_bridge jni_browser html_tokenizer html_tree dom layout form image timing
             browser browser_fetch browser_ws websocket browser_load browser_tab browser_about browser_commands sources table panels netlog chrome chrome_phone config config_shipped url session page_store file_io text_decode download browser_download"
    C_OBJECTS=""
    for name in $C_NAMES; do
        timeout 600 "$LLVM/clang" --target="$triple" $CFLAGS -Wall -Wextra -Werror -I"$QJS" -I"$ROOT/src/c" \
            -c "$ROOT/src/c/$name.c" -o "$objects/$name.o"
        C_OBJECTS="$C_OBJECTS $objects/$name.o"
    done
    timeout 600 "$LLVM/clang" --target="$triple" $LDFLAGS $C_OBJECTS \
        "$objects/quickjs.o" "$objects/libregexp.o" "$objects/libunicode.o" "$objects/dtoa.o" \
        -lm -lmediandk -laaudio -landroid -ldl -o "$objects/libbrowser.so"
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
    --version-code "$VERSION_CODE" --version-name "$VERSION_NAME" \
    -A "$ROOT/src/js" -A "$ROOT/src/assets" ${EXTRA_ASSETS:+-A "$EXTRA_ASSETS"} \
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
    --out "$OUT/browser-unnamed.apk" "$OUT/aligned.apk"
rm -f "$OUT/unaligned.apk" "$OUT/aligned.apk" "$OUT/browser-unnamed.apk.idsig"

if [ -n "$DEV" ]; then
    APK=$OUT/browser-dev$SUFFIX.apk
    mv -f "$OUT/browser-unnamed.apk" "$APK"
else
    APK=$OUT/browser-$COMMIT$SUFFIX.apk
    release_place "$OUT/browser-unnamed.apk" "$APK"
fi
ls -l "$APK"
SHA256=$(sha256sum "$APK" | cut -d' ' -f1)
echo "$SHA256  $APK  versionCode $VERSION_CODE  versionName $VERSION_NAME"
