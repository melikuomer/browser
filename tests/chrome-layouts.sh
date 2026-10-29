#!/usr/bin/env bash
# Screenshots of the chrome placed by layout lines (#105) on the Linux skin: a view beside the
# page, the toolbar moved to the bottom, the tab strip left out, the console and the palette with
# the toolbar at the bottom. There is no "before" for these; they are looked at, and the trace's
# "panels" lines say where the core put the page each time.
#   tests/chrome-layouts.sh BINARY OUT_DIR [SIZE]     default size 1024x700
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BINARY=$1
OUT=$2
SIZE=${3:-1024x700}
mkdir -p "$OUT"
export DRIVE=$ROOT/out/chrome-layouts-drive
DRIVER=$ROOT/scripts/drive-linux.sh
PORT=${PORT:-8766}
(cd "$ROOT/tests/fixtures" && exec timeout 600 python3 -m http.server "$PORT" --bind 127.0.0.1) > /dev/null 2>&1 &
SERVER=$!
trap 'kill $SERVER 2> /dev/null; "$DRIVER" stop > /dev/null' EXIT
sleep 1
"$DRIVER" start --binary "$BINARY" --size "$SIZE" "http://127.0.0.1:$PORT/chrome-select.html" > /dev/null
for _ in $(seq 100); do
    grep -q 'title=Chrome screens' "$DRIVE/trace.log" 2> /dev/null && break
    sleep 0.1
done
sleep 1.5
step() {
    sleep 1
    "$DRIVER" grab "$OUT/$SIZE-$1.png"
    echo "$1: $(grep 'panels count' "$DRIVE/trace.log" | tail -1)"
}
"$DRIVER" cmd panel.add tab.media
step view-beside-page
"$DRIVER" cmd config.set panel 4 layout 1 toolbar 40px
step toolbar-at-bottom
"$DRIVER" cmd config.set panel 3 layout 99 tabs 34px
step no-tab-strip
"$DRIVER" cmd console.toggle
step console-toolbar-at-bottom
"$DRIVER" cmd console.toggle
"$DRIVER" input key l ctrl
"$DRIVER" input type '>re'
step palette-opens-upward
"$DRIVER" input key Escape
"$DRIVER" stop > /dev/null
