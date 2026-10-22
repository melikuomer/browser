#!/usr/bin/env bash
# Kagi's fetchStream path (#75) against a local stream server (tests/kagi_stream/server.py),
# through both platforms: the one the phone runs (SiteProbe: Browser.java's HttpURLConnection
# exchange) and the host's C one (site_probe). Each prints the page's record of what
# fetchStream saw; tests/kagi_stream/check.py judges it. Exit 0 when both pass.
#   tests/kagi_stream/check.sh [js directory, default src/js]
# out/host/libbrowser.so comes from tests/run.sh (or tests/wpt/build-lib.sh).
set -euo pipefail
source "$HOME/tools/env.sh"
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
JS=$(cd "${1:-$ROOT/src/js}" && pwd)
OUT=$ROOT/out/host/kagi-stream
mkdir -p "$OUT"
timeout 600 "$ROOT/tests/build-site-probe.sh"
CLASSES=$OUT/java
J=$ROOT/src/java/dev/meliksah/browser
timeout 300 javac -encoding UTF-8 -nowarn -d "$CLASSES" "$J/Browser.java" "$J/DisplayList.java" "$ROOT/tests/HostSkin.java" \
    "$ROOT/tests/SiteProbe.java" "$ROOT/tests/Screenshot.java" 2>&1 | grep -v '^Note:' || true
PORT_FILE=$OUT/port
rm -f "$PORT_FILE"
python3 "$ROOT/tests/kagi_stream/server.py" "$PORT_FILE" 2> "$OUT/server.log" &
SERVER=$!
trap 'kill "$SERVER" 2>/dev/null || true' EXIT
for attempt in $(seq 1 100); do
    [ -s "$PORT_FILE" ] && break
    sleep 0.1
done
PORT=$(cat "$PORT_FILE")
URL="http://127.0.0.1:$PORT/search?q=browser"
EVAL='JSON.stringify(window.__kagi)'
echo "(server on 127.0.0.1:$PORT; JS from $JS; $(java -version 2>&1 | head -1))"
status=0
timeout 120 java -Djava.library.path="$ROOT/out/host" -Dprobe.steps=300 -Dprobe.sleepMs=20 -Dprobe.eval="$EVAL" -cp "$CLASSES" \
    dev.meliksah.browser.SiteProbe "$JS/prelude.js" "$URL" > "$OUT/siteprobe.txt" 2>&1 || true
python3 "$ROOT/tests/kagi_stream/check.py" "$OUT/siteprobe.txt" "SiteProbe (Java platform)" || status=1
timeout 120 "$ROOT/out/host/site_probe" --prelude "$JS/prelude.js" --run-ms 8000 --until 'window.__kagi && window.__kagi.done' --eval "$EVAL" "$URL" \
    > "$OUT/site_probe.txt" 2>&1 || true
python3 "$ROOT/tests/kagi_stream/check.py" "$OUT/site_probe.txt" "site_probe (host C platform)" || status=1
grep 'Accept' "$OUT/server.log" | head -2 || true
exit $status
