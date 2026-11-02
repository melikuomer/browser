#!/usr/bin/env bash
# Screenshots of layouts made with the #106 editing commands on the Linux skin: the URL bar at
# the bottom, the console on the right, a vertical tab list on the left, all three at once, two
# pages side by side, views split and stacked, and a seam dragged with the mouse. Each step
# starts from panel.reset; the ids after a reset are known (the shipped layout's are 1-6, the
# first new one is 7). There is no "before": they are looked at, and the trace's "panels" lines
# say where the core put the page each time.
#   tests/panels-layouts.sh BINARY OUT_DIR [SIZE]     default size 1024x700
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BINARY=$1
OUT=$2
SIZE=${3:-1024x700}
mkdir -p "$OUT"
export DRIVE=$ROOT/out/panels-layouts-drive
DRIVER=$ROOT/scripts/drive-linux.sh
PORT=${PORT:-8767}
(cd "$ROOT/tests/fixtures" && exec timeout 900 python3 -m http.server "$PORT" --bind 127.0.0.1) > /dev/null 2>&1 &
SERVER=$!
trap 'kill $SERVER 2> /dev/null; "$DRIVER" stop > /dev/null' EXIT
sleep 1
"$DRIVER" start --binary "$BINARY" --size "$SIZE" "http://127.0.0.1:$PORT/example.com.html" "http://127.0.0.1:$PORT/chrome-select.html" > /dev/null
for _ in $(seq 100); do
    grep -q 'title=Chrome screens' "$DRIVE/trace.log" 2> /dev/null && break
    sleep 0.1
done
sleep 1.5
step() {
    sleep 1.2
    "$DRIVER" grab "$OUT/$SIZE-$1.png"
    echo "$1: $(grep 'panels count' "$DRIVE/trace.log" | tail -1)"
}
# The pieces' shipped ids: 3 the tab strip, 4 the toolbar, 5 the page, 6 the console.
"$DRIVER" cmd panel.move.down 4
step url-bar-bottom
"$DRIVER" cmd panel.reset
"$DRIVER" cmd console.toggle
"$DRIVER" js 'console.log("the console, moved to the right")' > /dev/null
"$DRIVER" cmd panel.move.right 6
step console-right
"$DRIVER" cmd console.toggle
"$DRIVER" cmd panel.reset
"$DRIVER" cmd panel.move.left 3
step tabs-left
"$DRIVER" cmd panel.move.down 4
"$DRIVER" cmd console.toggle
"$DRIVER" cmd panel.move.right 6
step all-three
# The file those three moves wrote (config.txt in the profile), kept beside the screenshots.
sleep 0.5
find "$DRIVE/profile" -name config.txt -exec cat {} \; > "$OUT/$SIZE-all-three-config.txt"
cat "$OUT/$SIZE-all-three-config.txt"
"$DRIVER" cmd console.toggle
"$DRIVER" cmd panel.reset
"$DRIVER" cmd panel.split.right page
sleep 2
step two-pages
"$DRIVER" cmd panel.reset
"$DRIVER" cmd panel.focus 5
"$DRIVER" cmd panel.split.right tab.timing
"$DRIVER" cmd panel.split.down browser.tabs
step views-split
# The view split first is 8 (7 is the split around the page); the one just made has the keyboard.
"$DRIVER" cmd panel.move.into 8
step views-stacked
"$DRIVER" cmd panel.reset
"$DRIVER" cmd panel.split.right tab.log
sleep 1
# The seam between the page and the view: at x = width / 2. A drag with the mouse to 3/4.
width=${SIZE%x*}
"$DRIVER" input drag $((width / 2)) 300 $((width * 3 / 4)) 300 8
step seam-dragged
"$DRIVER" cmd panel.reset
step reset
"$DRIVER" stop > /dev/null
