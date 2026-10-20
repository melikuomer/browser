#!/usr/bin/env bash
# web-platform-tests on the host (milestone 10): fonts and classes in place, then
# tests/wpt/run.py with the given arguments. out/host/libbrowser.so comes from tests/run.sh.
#   tests/wpt/wpt.sh --out reports/conformance/wpt-baseline dom url ...
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
FONTS=$ROOT/out/fonts
mkdir -p "$FONTS"
for font in RobotoStatic-Regular.ttf DroidSansMono.ttf; do
    [ -f "$FONTS/$font" ] || cp "/var/lib/lxc/redroid/rootfs/system/fonts/$font" "$FONTS/"
done
[ -f "$FONTS/Ahem.ttf" ] || cp "$ROOT/src/assets/Ahem.ttf" "$FONTS/"
printf 'version=1\nallfonts.default=roboto\nfilename.roboto=%s/RobotoStatic-Regular.ttf\nsequence.allfonts=default\n' "$FONTS" > "$FONTS/fontconfig.properties"
CLASSES=$ROOT/out/host/wpt-java
mkdir -p "$CLASSES"
J=$ROOT/src/java/dev/meliksah/browser
timeout 300 javac -encoding UTF-8 -nowarn -d "$CLASSES" "$J/JsEngine.java" "$J/Page.java" "$J/Dom.java" "$J/DisplayList.java" "$J/PageScripts.java" \
    "$J/Session.java" "$J/PageStore.java" "$ROOT/tests/Screenshot.java" "$ROOT/tests/wpt/WptRunner.java" 2>&1 | grep -v '^Note:' || true
exec python3 "$ROOT/tests/wpt/run.py" --root "${WPT_ROOT:-$HOME/tools/wpt}" "$@"
