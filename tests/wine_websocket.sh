#!/usr/bin/env bash
# The Windows exe's WebSocket (#193) under Wine: a fresh prefix under out/, a private Xvfb, the page named
# on the exe's command line (never typed), tests/ws_server.py's log as the record. Wine is not Windows:
# this shows the WinHTTP WebSocket calls do what the skin expects on one implementation of them.
#   tests/wine_websocket.sh [exe, default out/browser-dev.exe]      not part of tests/run.sh
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
EXE=${1:-$ROOT/out/browser-dev.exe}
WORK=$ROOT/out/c193
mkdir -p "$WORK"
export WINEPREFIX=$WORK/wine WINEDEBUG=-all DISPLAY=:193
rm -f "$WORK/wport"
python3 "$ROOT/tests/ws_server.py" "$WORK/wport" > "$WORK/wine-server.log" 2>&1 &
SERVER=$!
Xvfb :193 -screen 0 1280x1024x24 -nolisten tcp > "$WORK/xvfb.log" 2>&1 &
XVFB=$!
cleanup() { wineserver -k 2> /dev/null; kill "$SERVER" "$XVFB" 2> /dev/null; }
trap cleanup EXIT
for _ in $(seq 50); do [ -s "$WORK/wport" ] && break; sleep 0.2; done
PORT=$(cat "$WORK/wport")
timeout 90 wine "$EXE" "http://127.0.0.1:$PORT/wstest.html" > "$WORK/wine-run.log" 2>&1 &
for _ in $(seq 45); do curl -s "http://127.0.0.1:$PORT/log" | grep -q '^report' && break; sleep 2; done
log=$(curl -s "http://127.0.0.1:$PORT/log")
echo "$log"
if grep -q '^echo close 3000 from the page' <<< "$log" && grep -q '^report open | text:text from the page | binary:1,2,3 | close:3000:true' <<< "$log"; then
    echo "wine_websocket: PASS"
else
    echo "wine_websocket: FAIL"
    exit 1
fi
