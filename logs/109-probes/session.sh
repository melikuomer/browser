#!/usr/bin/env bash
# session.sh <minutes> <tag> [binary]: one long YouTube session on the Linux build under the drive script.
# Every ~20 s: fetch wrapped to clone() googlevideo answers (both sides read at different paces, some
# clones dropped), the DOM pulled through 50 KB console lines (console held at its cap), a seek, a
# play/pause, a quality-ish change (playbackRate), and every few minutes a new watch page.
set -uo pipefail
ROOT=/home/meliksah/projects/browser-wt/heap
MINUTES=$1
TAG=$2
BINARY=${3:-$ROOT/out/browser-asan-linux}
export DRIVE=/tmp/claude-1000/-home-meliksah-projects/52ab481a-b41d-5173-b56f-acd782535baf/scratchpad/drive-$TAG
D=$ROOT/scripts/drive-linux.sh
OUT=$ROOT/logs/$(date +%H%M%S)-109-session-$TAG
mkdir -p "$OUT"
export ASAN_OPTIONS=${ASAN_OPTIONS:-detect_leaks=0:halt_on_error=1:abort_on_error=0:log_path=$OUT/asan}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1:log_path=$OUT/ubsan}
VIDEOS=(YQHsXMglC9A dQw4w9WgXcQ kJQP7kiw5Fk 9bZkp7q19f0 JGwWNGJdvx8 RgKAFK5djSk)
"$D" start --binary "$BINARY" --size 412x915 "https://m.youtube.com/?app=m&persist_app=1" > "$OUT/start.txt"
sleep 40
"$D" cmd navigate "https://m.youtube.com/watch?v=${VIDEOS[0]}&app=m"
sleep 40
"$D" input click 206 190
PID=$(cat "$DRIVE/pid")
WRAP='(function(){ if (window.__w109) return "wrapped already"; window.__w109 = 1; window.__clones = 0; window.__cloneBytes = 0; var real = window.fetch; window.fetch = function(input, init) { var url = typeof input === "string" ? input : (input && input.url) || ""; return real.apply(this, arguments).then(function (r) { if (/googlevideo|videoplayback|youtubei|qoe/.test(url)) { window.__clones++; var copy = r.clone(); if (window.__clones % 3 === 0) { var reader = copy.body && copy.body.getReader(); if (reader) { var slow = function () { setTimeout(function () { reader.read().then(function (p) { if (!p.done) { window.__cloneBytes += p.value.length; slow(); } }, function(){}); }, 50); }; slow(); } } else if (window.__clones % 3 === 1) { copy.arrayBuffer().then(function (b) { window.__cloneBytes += b.byteLength; }, function(){}); } } return r; }); }; return "wrapped"; })()'
start=$(date +%s)
round=0
while :; do
    now=$(date +%s)
    [ $((now - start)) -ge $((MINUTES * 60)) ] && break
    if ! kill -0 "$PID" 2> /dev/null; then echo "DIED at round $round after $((now - start)) s" >> "$OUT/events.txt"; break; fi
    round=$((round + 1))
    "$D" js "$WRAP" > /dev/null
    # The DOM through 50 KB console lines, like #99.
    "$D" js 'var __h = document.documentElement.outerHTML; for (var __i = 0; __i < __h.length && __i < 1000000; __i += 50000) console.log(__h.slice(__i, __i + 50000)); "dom " + __h.length' > /dev/null
    case $((round % 6)) in
    0) "$D" js 'var v = document.querySelector("video"); v ? (v.currentTime = Math.random() * (v.duration || 60), "seek " + v.currentTime) : "no video"' > /dev/null ;;
    1) "$D" js 'var v = document.querySelector("video"); v ? (v.play().catch(function(){}), "play") : "no video"' > /dev/null ;;
    2) "$D" js 'var v = document.querySelector("video"); v ? (v.playbackRate = [0.5, 1, 1.5, 2][Math.floor(Math.random()*4)], "rate") : "no video"' > /dev/null ;;
    3) "$D" js 'var v = document.querySelector("video"); v ? (v.pause(), "pause") : "no video"' > /dev/null ;;
    4) "$D" js 'var w = new Worker(URL.createObjectURL(new Blob(["onmessage=function(e){postMessage(new Uint8Array(e.data.n))}"]))); w.onmessage = function(e){ w.terminate(); }; w.postMessage({n: 1 << 20}); "worker"' > /dev/null ;;
    5) "$D" js 'var v = document.querySelector("video"); v ? (v.currentTime = 0, v.play().catch(function(){}), "restart") : "no video"' > /dev/null ;;
    esac
    if [ $((round % 12)) -eq 0 ]; then
        next=${VIDEOS[$(( (round / 12) % ${#VIDEOS[@]} ))]}
        "$D" cmd navigate "https://m.youtube.com/watch?v=$next&app=m"; sleep 30; "$D" input click 206 190
        echo "round $round navigate $next" >> "$OUT/events.txt"
    fi
    "$D" js '"stats clones=" + window.__clones + " bytes=" + window.__cloneBytes + " v=" + (document.querySelector("video") ? document.querySelector("video").currentTime : -1)' | tail -c 300 >> "$OUT/events.txt"
    echo >> "$OUT/events.txt"
    sleep 8
done
alive=no
kill -0 "$PID" 2> /dev/null && alive=yes
echo "end rounds=$round alive=$alive seconds=$(( $(date +%s) - start ))" >> "$OUT/events.txt"
"$D" stop > /dev/null
sleep 2
cp "$DRIVE/trace.log" "$OUT/trace.log" 2> /dev/null
tail -c 20000 "$DRIVE/console.txt" > "$OUT/console-tail.txt" 2> /dev/null
grep -E 'ERROR: AddressSanitizer|runtime error|malloc\(\)|corrupted|SUMMARY' "$OUT"/* 2> /dev/null | head -20 > "$OUT/findings.txt"
echo "session $TAG done: rounds=$round alive=$alive; findings lines: $(wc -l < "$OUT/findings.txt"); $OUT"
