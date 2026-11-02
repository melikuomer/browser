#!/usr/bin/env bash
# Screenshots of the Linux skin's chrome in each of its states (#105), at several window sizes:
# tabs + toolbar, an open <select>, the console with lines, the URL field focused, the palette.
# Run once with the binary before a chrome change and once after, then compare with cmp: the
# chrome moving into the core must not change a pixel (or each difference gets explained).
#   tests/chrome-screens.sh BINARY OUT_DIR [SIZE ...]     default sizes 1280x800 1024x700 640x480 412x800
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BINARY=$1
OUT=$2
shift 2
SIZES=("$@")
[ ${#SIZES[@]} -eq 0 ] && SIZES=(1280x800 1024x700 640x480 412x800)
mkdir -p "$OUT"
# The drive state lives on disk beside the build (the 2 GB /tmp ran out once, #136).
export DRIVE=$ROOT/out/chrome-screens-drive
DRIVER=$ROOT/scripts/drive-linux.sh
# A fixed port: the address shows in the URL field, so both runs must type the same one.
PORT=${PORT:-8765}
(cd "$ROOT/tests/fixtures" && exec timeout 900 python3 -m http.server "$PORT" --bind 127.0.0.1) > /dev/null 2>&1 &
SERVER=$!
trap 'kill $SERVER 2> /dev/null; "$DRIVER" stop > /dev/null' EXIT
sleep 1
for size in "${SIZES[@]}"; do
    "$DRIVER" start --binary "$BINARY" --size "$size" "http://127.0.0.1:$PORT/example.com.html" "http://127.0.0.1:$PORT/chrome-select.html" > /dev/null
    for _ in $(seq 100); do
        grep -q 'title=Chrome screens' "$DRIVE/trace.log" 2> /dev/null && break
        sleep 0.1
    done
    sleep 1.5
    "$DRIVER" grab "$OUT/$size-tabs.png"
    # The select sits at CSS (20, 20) on the page; the page starts below the 74 px chrome. Density 1 on Xvfb.
    "$DRIVER" input click 60 114
    sleep 1
    "$DRIVER" grab "$OUT/$size-select.png"
    "$DRIVER" input click 2 2
    sleep 0.5
    "$DRIVER" cmd console.toggle
    "$DRIVER" js 'console.log("hello from the console")' > /dev/null
    "$DRIVER" js 'console.error("Error: a red line")' > /dev/null
    sleep 1
    "$DRIVER" grab "$OUT/$size-console.png"
    "$DRIVER" input key l ctrl
    sleep 1
    "$DRIVER" grab "$OUT/$size-url-focus.png"
    "$DRIVER" input type '>re'
    sleep 1
    "$DRIVER" grab "$OUT/$size-palette.png"
    "$DRIVER" input key Escape
    "$DRIVER" stop > /dev/null
    echo "$size: $(ls "$OUT"/"$size"-*.png | wc -l) screens"
done
