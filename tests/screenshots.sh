#!/usr/bin/env bash
# Host screenshots of real pages through the app's own pipeline (tests/Screenshot.java), into
# reports/screens/. Needs out/host/libbrowser.so (tests/run.sh builds it) and out/fonts (Android's
# Roboto and Droid Sans Mono, copied from the redroid rootfs on this VM; Java2D has no other fonts).
#   tests/screenshots.sh name=url...      default: the five milestone 7 pages
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
source "$HOME/tools/env.sh"
FONTS=$ROOT/out/fonts
mkdir -p "$FONTS"
for font in RobotoStatic-Regular.ttf DroidSansMono.ttf; do
    [ -f "$FONTS/$font" ] || cp "/var/lib/lxc/redroid/rootfs/system/fonts/$font" "$FONTS/"
done
printf 'version=1\nallfonts.default=roboto\nfilename.roboto=%s/RobotoStatic-Regular.ttf\nsequence.allfonts=default\n' "$FONTS" > "$FONTS/fontconfig.properties"
CLASSES=$ROOT/out/host/screenshot-java
rm -rf "$CLASSES"
mkdir -p "$CLASSES"
J=$ROOT/src/java/dev/meliksah/browser
timeout 300 javac -encoding UTF-8 -d "$CLASSES" "$J/JsEngine.java" "$J/Page.java" "$J/Dom.java" "$J/DisplayList.java" "$J/PageScripts.java" \
    "$J/Session.java" "$J/PageStore.java" "$ROOT/tests/Screenshot.java"
PAGES=("$@")
if [ ${#PAGES[@]} -eq 0 ]; then
    PAGES=(google-search=https://www.google.com/search?q=hello duckduckgo=https://duckduckgo.com/ kagi=https://kagi.com/
           wikipedia=https://en.m.wikipedia.org/wiki/Web_browser hackernews=https://news.ycombinator.com/)
fi
timeout 900 java -Djava.awt.headless=true -Dsun.awt.fontconfig="$FONTS/fontconfig.properties" -Djava.library.path="$ROOT/out/host" \
    -cp "$CLASSES" dev.meliksah.browser.Screenshot "$ROOT/src/js" "$FONTS" "$ROOT/reports/screens" "$ROOT/tests/fixtures/sites" "${PAGES[@]}"
