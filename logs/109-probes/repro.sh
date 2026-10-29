#!/usr/bin/env bash
# repro.sh <binary> <tag> <minutes>: YouTube's mobile watch page held at 240p (the page's own player
# API, setPlaybackQualityRange('small')), glibc's malloc checks on and big blocks kept off mmap so a
# few bytes past a 409 KB picture land on a chunk header. Records whether the process survived.
set -uo pipefail
ROOT=/home/meliksah/projects/browser-wt/heap
BINARY=$1
TAG=$2
MINUTES=$3
export DRIVE=/tmp/claude-1000/-home-meliksah-projects/52ab481a-b41d-5173-b56f-acd782535baf/scratchpad/drive-$TAG
D=$ROOT/scripts/drive-linux.sh
OUT=$ROOT/logs/$(date +%H%M%S)-109-repro-$TAG
mkdir -p "$OUT"
GLIBC_TUNABLES=glibc.malloc.mmap_threshold=33554432:glibc.malloc.check=3 LD_PRELOAD=/usr/lib/x86_64-linux-gnu/libc_malloc_debug.so.0 MALLOC_PERTURB_=165 \
    "$D" start --binary "$BINARY" --size 412x915 "https://m.youtube.com/?app=m&persist_app=1" > "$OUT/start.txt"
PID=$(cat "$DRIVE/pid")
sleep 25
"$D" cmd navigate "https://m.youtube.com/watch?v=YQHsXMglC9A&app=m"
sleep 25
"$D" input click 206 190
start=$(date +%s)
while [ $(( $(date +%s) - start )) -lt $((MINUTES * 60)) ]; do
    kill -0 "$PID" 2> /dev/null || break
    printf '%s\n' 'var p = document.getElementById("movie_player"); if (p && p.setPlaybackQualityRange) p.setPlaybackQualityRange("small", "small"); var v = document.querySelector("video"); console.log("q " + (v ? v.videoWidth + "x" + v.videoHeight + " t=" + v.currentTime.toFixed(1) + " paused=" + v.paused : "none"))' > "$DRIVE/control"
    sleep 10
done
alive=no
kill -0 "$PID" 2> /dev/null && alive=yes
grep -a '^q ' "$DRIVE/console.txt" | tail -5 > "$OUT/quality.txt"
"$D" stop > /dev/null 2>&1
sleep 2
cp "$DRIVE/trace.log" "$OUT/trace.log" 2> /dev/null
grep -a -E 'malloc|corrupt|free\(\)|double free|Segmentation|signal' "$OUT/trace.log" | tail -5 > "$OUT/findings.txt"
echo "repro $TAG: alive=$alive after $(( $(date +%s) - start )) s; quality: $(tail -1 "$OUT/quality.txt"); findings: $(head -c 300 "$OUT/findings.txt"); $OUT"
