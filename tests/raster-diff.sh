#!/usr/bin/env bash
# raster.c against the Java2D reference painter (tests/Screenshot.java render) on the saved
# site fixtures (#70). Per fixture and layout width: tests/raster_fixtures lays the page out
# (HTML + saved sheets, no scripts) and draws its list with raster.c; tests/RasterReference
# paints the same list with Java2D and compares, text apart from everything else. PNGs of
# both and a diff picture land in out/raster/; the raw BGRA dumps are deleted as soon as
# they are compared (each is up to ~20 MB).
#   tests/raster-diff.sh                      412 px at 2x and 1920 px at 1x, all fixtures
#   SITES="hackernews github" tests/raster-diff.sh
#   CONFIGS="412 915 2 2400" tests/raster-diff.sh     width, viewport height, scale, CSS px drawn
# tests/run.sh runs it as the raster_diff suite on three fixtures.
# Tolerance (reports/windows/raster.md): a pixel outside text and strokes matches when no
# channel differs by more than TOLERANCE/255, and a fixture passes when FRACTION of them do.
# 16/255 because Java2D's rasterizer (Marlin) samples 8 sub-rows per pixel: a horizontal
# edge at a fractional y comes out up to 1/16 of full coverage off the exact area raster.c
# computes (measured: edge at y 783.3125, exact 0.6875 = 175, Java2D 0.75 = 191).
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
source "$HOME/tools/env.sh"
CC=${HOST_CC:-/usr/bin/gcc}
TOLERANCE=${TOLERANCE:-16}
FRACTION=${FRACTION:-0.9999}
FONTS=$ROOT/out/fonts
OUT=$ROOT/out/raster
mkdir -p "$FONTS" "$OUT"
for font in RobotoStatic-Regular.ttf DroidSansMono.ttf; do
    if [ ! -f "$FONTS/$font" ]; then
        if [ ! -r "/var/lib/lxc/redroid/rootfs/system/fonts/$font" ]; then
            echo "suite raster_diff skipped: no $font in $FONTS or the redroid rootfs (the reference painter's fonts)"
            exit 0
        fi
        cp "/var/lib/lxc/redroid/rootfs/system/fonts/$font" "$FONTS/"
    fi
done
[ -f "$FONTS/Ahem.ttf" ] || cp "$ROOT/src/assets/Ahem.ttf" "$FONTS/"
printf 'version=1\nallfonts.default=roboto\nfilename.roboto=%s/RobotoStatic-Regular.ttf\nsequence.allfonts=default\n' "$FONTS" > "$FONTS/fontconfig.properties"
CORE="arena html_tokenizer html_tree dom layout selector form image css style raster"
SOURCES=$(for name in $CORE; do echo "$ROOT/src/c/$name.c"; done)
timeout 600 $CC -O2 -g -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror -I"$ROOT/src/c" -I"$ROOT/tests" \
    "$ROOT/tests/raster_fixtures.c" $SOURCES -lm -o "$OUT/raster_fixtures"
CLASSES=$OUT/java
rm -rf "$CLASSES"
mkdir -p "$CLASSES"
J=$ROOT/src/java/dev/meliksah/browser
# Screenshot.java loads pages through the core since #67 (Browser.java, HostSkin.java); only its
# render() is used here, but it compiles with them.
timeout 300 javac -encoding UTF-8 -nowarn -d "$CLASSES" "$J/Browser.java" "$J/DisplayList.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/Screenshot.java" "$ROOT/tests/RasterReference.java" 2>&1 | grep -v '^Note:' || true
SITES=${SITES:-"hackernews github wikipedia dotnet google-home kagi kagi-serp marginalia wikipedia-portal duckduckgo google-search"}
echo "(cc: $($CC --version | head -1); java: $(java -version 2>&1 | head -1); tree $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty); tolerance $TOLERANCE/255 for $FRACTION of non-text pixels)"
failed=0
# width, viewport height, scale, CSS px of the page drawn (from its top)
CONFIGS=${CONFIGS:-"412 915 2 2400;1920 1080 1 2400"}
IFS=';' read -r -a CONFIG_LIST <<< "$CONFIGS"
for config in "${CONFIG_LIST[@]}"; do
    read -r width viewport scale tallest <<< "$config"
    echo "---- layout width $width, viewport $viewport, scale $scale, first $tallest CSS px"
    for site in $SITES; do
        timeout 120 "$OUT/raster_fixtures" "$ROOT/tests/fixtures/sites" "$FONTS" "$OUT" "$width" "$viewport" "$scale" "$tallest" "$site" || failed=$((failed + 1))
        timeout 300 java -Djava.awt.headless=true -Dsun.awt.fontconfig="$FONTS/fontconfig.properties" -cp "$CLASSES" \
            dev.meliksah.browser.RasterReference "$FONTS" "$OUT" "$TOLERANCE" "$FRACTION" "$site-$width" | grep -v '^raster diff:' || failed=$((failed + 1))
        rm -f "$OUT/$site-$width.bgra"
    done
done
echo "suite raster_diff: passed $(( ${#CONFIG_LIST[@]} * $(echo $SITES | wc -w) - failed )) failed $failed skipped 0"
exit "$failed"
