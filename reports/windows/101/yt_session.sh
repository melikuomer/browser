#!/usr/bin/env bash
# One YouTube session on the Linux build: start, hook Request bodies, click play, sample until
# t > 75 s or the element is reset; save the first and last SABR bodies; print PASS/FAIL.
#   yt_session.sh NAME [REFUSE]
set -uo pipefail
ROOT=/home/meliksah/projects/browser-wt/wmedia
export DRIVE=/tmp/drive-w-9f071a
export BROWSER_MEDIA_REFUSE=${2:-}
OUT=/tmp/w-9f071a/sessions/$1
mkdir -p "$OUT"
cd "$ROOT"
timeout 20 scripts/drive-linux.sh stop > /dev/null 2>&1
(timeout 3600 scripts/drive-linux.sh start --binary out/browser-dev101x-linux --size 1280x800 --alsa-file 'https://www.youtube.com/watch?v=YQHsXMglC9A' > /dev/null 2>&1 &)
sleep 22
timeout 15 scripts/drive-linux.sh js "$(cat /tmp/w-9f071a/tools/hook4.js)" > /dev/null
timeout 20 scripts/drive-linux.sh input click 640 408
J=$(cat /tmp/w-9f071a/tools/sample.js)
verdict=UNKNOWN
for i in $(seq 1 14); do
    sleep 7
    line=$(timeout 20 scripts/drive-linux.sh js "$J" | grep -a 'S t=' | tail -1)
    echo "$line" | cut -c1-100 >> "$OUT/samples.txt"
    t=$(echo "$line" | sed -n 's/.*S t=\([0-9.]*\).*/\1/p')
    if echo "$line" | grep -q 'rs=0 ns=0'; then verdict=FAIL; break; fi
    if [ -n "$t" ] && [ "$(echo "$t > 75" | bc)" = 1 ]; then verdict=PASS; break; fi
done
n=$(timeout 30 scripts/drive-linux.sh js "window.__bodies.length" | tail -1 | sed 's/^< //')
for k in 0 1 2 -2 -1; do
    timeout 30 scripts/drive-linux.sh js "(window.__bodies.slice($k)[0]||'')" | tail -1 | sed 's/^< //' > "$OUT/body$k.txt"
done
cp "$DRIVE/trace.log" "$OUT/trace.log"
cp "$DRIVE/console.txt" "$OUT/console.txt"
echo "$1 refuse=${2:-none} $verdict bodies=$n last=$(tail -1 "$OUT/samples.txt")"
