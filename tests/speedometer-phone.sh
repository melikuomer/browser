#!/usr/bin/env bash
# Host repro of the owner's phone run of the Speedometer page (m8.3): the mirrored runner on
# loopback, SiteProbe with the app's 412 px layout path, PNGs of the layout at chosen steps and
# an optional tap on Start Test. Extra -D flags go straight to the JVM.
#   tests/speedometer-phone.sh [-Dprobe.tapStep=300 ...] [url suffix, default index.html]
#   PNGs: out/phone/speedometer-<step>.png
set -uo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PORT=${PORT:-8031}
if ! curl -s -o /dev/null "http://127.0.0.1:$PORT/index.html"; then
    (cd "$ROOT/tests/fixtures/speedometer" && exec timeout 7200 python3 -m http.server "$PORT" --bind 127.0.0.1 >/dev/null 2>&1) &
    sleep 1
fi
FLAGS=()
SUFFIX=index.html
for argument in "$@"; do
    case $argument in
    -D*) FLAGS+=("$argument") ;;
    *) SUFFIX=$argument ;;
    esac
done
FONTS=$ROOT/out/fonts
mkdir -p "$FONTS"
for font in RobotoStatic-Regular.ttf DroidSansMono.ttf; do
    [ -f "$FONTS/$font" ] || cp "/var/lib/lxc/redroid/rootfs/system/fonts/$font" "$FONTS/"
done
printf 'version=1\nallfonts.default=roboto\nfilename.roboto=%s/RobotoStatic-Regular.ttf\nsequence.allfonts=default\n' "$FONTS" > "$FONTS/fontconfig.properties"
SRC=$ROOT/src/java/dev/meliksah/browser
mkdir -p "$ROOT/out/phone"
timeout 300 javac -encoding UTF-8 -d "$ROOT/out/host/java" "$SRC/Page.java" "$SRC/PageScripts.java" "$SRC/JsEngine.java" "$SRC/Dom.java" \
    "$SRC/DisplayList.java" "$SRC/Session.java" "$SRC/PageStore.java" "$ROOT/tests/SiteProbe.java" "$ROOT/tests/Screenshot.java"
timeout 600 java -Xss64m -Djava.awt.headless=true -Dsun.awt.fontconfig="$FONTS/fontconfig.properties" -Dprobe.fonts="$FONTS" -Dprobe.png="$ROOT/out/phone/speedometer" -Dprobe.sleepMs=16 "${FLAGS[@]}" \
    -Djava.library.path="$ROOT/out/host" -cp "$ROOT/out/host/java" dev.meliksah.browser.SiteProbe "$ROOT/src/js/prelude.js" \
    "http://127.0.0.1:$PORT/$SUFFIX"
