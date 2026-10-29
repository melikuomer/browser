#!/usr/bin/env bash
# Screenshots of panels (#104) on the Linux skin, on a private Xvfb, from local fixtures:
#   default view (before), a panel beside a static page, the default view again after
#   panel.close (must be byte-identical to before), and tab.media beside a playing video.
#   tests/panels-screens.sh [OUT_DIR]      default reports/panels; needs out/browser-dev-linux
# The browser is driven through --control ("> name argument" runs a command, other lines run in
# the page's console); the trace (OUT_DIR/screens-trace.log) is what the waits read.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/reports/panels}
BINARY=${BINARY:-$ROOT/out/browser-dev-linux}
mkdir -p "$OUT" "$ROOT/out/linux"
source "$HOME/tools/env.sh"
source "$ROOT/scripts/xvfb-private.sh"
GRAB=$ROOT/out/linux/linux_grab
if [ ! -x "$GRAB" ] || [ "$ROOT/tests/linux_grab.c" -nt "$GRAB" ]; then
    timeout 120 cc -O1 -Wall -Wextra -Werror "$ROOT/tests/linux_grab.c" -lX11 -lz -o "$GRAB" || exit 1
fi
WORK=$(mktemp -d /tmp/panels-screens-XXXXXX)
start_private_xvfb "$WORK/xvfb.log" || { echo "no free display"; exit 1; }
PORT=$((8100 + RANDOM % 800))
(cd "$ROOT/tests/fixtures" && exec timeout 600 python3 -m http.server "$PORT" --bind 127.0.0.1) > "$WORK/http.log" 2>&1 &
SERVER=$!
mkfifo "$WORK/control"
TRACE=$OUT/screens-trace.log
export XDG_DATA_HOME=$WORK/data XDG_CACHE_HOME=$WORK/cache XDG_CONFIG_HOME=$WORK/config
sleep 1
DISPLAY=$DISPLAY_NAME timeout 600 "$BINARY" --trace --size 1280x800 --control "$WORK/control" "http://127.0.0.1:$PORT/example.com.html" 2> "$TRACE" &
BROWSER=$!
exec 7> "$WORK/control"
cleanup() {
    exec 7>&-
    kill "$BROWSER" "$SERVER" 2> /dev/null
    wait "$BROWSER" 2> /dev/null
    kill "$XVFB_PID" 2> /dev/null
    rm -rf "$WORK"
}
trap cleanup EXIT
# Waits until the trace has more than `lines` lines matching pattern (up to 20 s).
wait_for() {
    local pattern=$1 count=${2:-0}
    for _ in $(seq 1 200); do
        [ "$(grep -c -- "$pattern" "$TRACE")" -gt "$count" ] && return 0
        sleep 0.1
    done
    echo "timed out waiting for: $pattern" >&2
    return 1
}
grab() {
    sleep "${2:-1}"
    DISPLAY=$DISPLAY_NAME "$GRAB" "$OUT/$1" 0 0 1280 800 > /dev/null && echo "grabbed $OUT/$1"
}
wait_for 'title=Example Domain' || exit 1
grab linux-default-before.png 1.5
panels=$(grep -c '^panels ' "$TRACE")
echo "> panel.add browser.tabs" >&7
wait_for '^panels count=1' && grab linux-panel-tabs.png
echo "> panel.add config" >&7
wait_for '^panels count=2' && grab linux-panels-tabs-config.png
echo "> panel.close" >&7
echo "> panel.close" >&7
wait_for '^panels count=0' && grab linux-default-after.png 1.5
if cmp -s "$OUT/linux-default-before.png" "$OUT/linux-default-after.png"; then
    echo "default view after panel.close: identical to before (cmp)"
else
    echo "default view after panel.close: DIFFERS from before"
fi
# A playing video with tab.media beside it.
echo "> navigate http://127.0.0.1:$PORT/media/element.html" >&7
wait_for 'title=media element' || exit 1
sleep 1
echo "var v = document.getElementById('v'); v.loop = true; v.play(); 'playing'" >&7
sleep 1
echo "> panel.add tab.media" >&7
wait_for '^panels count=1' 1 && grab linux-media-panel.png 2
grep -c '^paint ' "$TRACE" | sed 's/^/paints: /'
