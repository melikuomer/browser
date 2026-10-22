#!/usr/bin/env bash
# Offline screenshots of the saved site fixtures that use tables or display: table (#64), through
# tests/Screenshot.java's fixture mode, into the given directory: before/after pictures of a layout
# change on the same bytes. Needs out/host/libbrowser.so (tests/run.sh or tests/wpt/build-lib.sh).
#   tests/screens-fixtures.sh <png dir>
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
source "$HOME/tools/env.sh"
OUTPUT=$1
mkdir -p "$OUTPUT"
FONTS=$ROOT/out/fonts
CLASSES=$ROOT/out/host/screenshot-java
mkdir -p "$CLASSES"
J=$ROOT/src/java/dev/meliksah/browser
timeout 300 javac -encoding UTF-8 -nowarn -d "$CLASSES" "$J/JsEngine.java" "$J/Page.java" "$J/Dom.java" "$J/DisplayList.java" "$J/PageScripts.java" \
    "$J/Session.java" "$J/PageStore.java" "$ROOT/tests/Screenshot.java" 2>&1 | grep -v '^Note:' || true
PAGES=(hackernews=fixture:hackernews@https://news.ycombinator.com/ github=fixture:github@https://github.com/
       wikipedia=fixture:wikipedia@https://en.m.wikipedia.org/wiki/Web_browser dotnet=fixture:dotnet@https://dotnet.microsoft.com/en-us/learn/dotnet/hello-world-tutorial/intro
       google-home=fixture:google-home@https://www.google.com/ kagi=fixture:kagi@https://kagi.com/ kagi-serp=fixture:kagi-serp@https://kagi.com/search?q=browser
       marginalia=fixture:marginalia@https://marginalia-search.com/ wikipedia-portal=fixture:wikipedia-portal@https://www.wikipedia.org/)
timeout 900 java -Djava.awt.headless=true -Dsun.awt.fontconfig="$FONTS/fontconfig.properties" -Djava.library.path="$ROOT/out/host" \
    -cp "$CLASSES" dev.meliksah.browser.Screenshot "$ROOT/src/js" "$FONTS" "$OUTPUT" "$ROOT/tests/fixtures/sites" "${PAGES[@]}"
