#!/usr/bin/env bash
# #165: A/B of the Turnstile widget's CPU on the offline replay ($REC, default out/turnstile-replay/rec, from a BROWSER_NET_RECORD load). Sides rotate A, B, A2 per
# round (A2 = A again: the A/A floor). Metric per run: the sum of core-thread browser_run calls of
# >= 1 s CPU (the widget's synchronous runs), plus each such run alone.
#   replay_ab.sh A_BINARY B_BINARY ROUNDS COUNT LOG     COUNT 2 = first challenge only (W1, ~6 s a
#   run), 5 = both challenges (W1 + W2, ~78 s a run: the second waits on api.js's 45 s watchcat).
set -uo pipefail
HERE=$(cd "$(dirname "$0")/../../.." && pwd)/out/turnstile-replay
SCRIPTS=$(cd "$(dirname "$0")" && pwd)
A=$1; B=$2; ROUNDS=$3; COUNT=$4; LOG=$5; REC=${REC:-$HERE/rec}
SECONDS_LIMIT=$([ "$COUNT" -le 2 ] && echo 40 || echo 150)
echo "# A=$A ($(sha256sum "$A" | cut -c1-12)) B=$B ($(sha256sum "$B" | cut -c1-12)) rounds=$ROUNDS count=$COUNT load $(cut -d' ' -f1-3 /proc/loadavg) $(date +%H:%M:%S)" | tee -a "$LOG"
for round in $(seq 1 "$ROUNDS"); do
    case $(( round % 3 )) in
    1) order="A B A2" ;;
    2) order="B A2 A" ;;
    *) order="A2 A B" ;;
    esac
    for side in $order; do
        binary=$A
        [ "$side" = B ] && binary=$B
        "$SCRIPTS/run.sh" "$binary" https://claude.ai/ "$SECONDS_LIMIT" "ab-$side" BROWSER_NET_REPLAY="$REC" BROWSER_QUIT_AFTER_COUNT="$COUNT"
        runs=$(grep -o 'longrun cpu_ms=[0-9.]*' "$HERE/runs/ab-$side/out.log" | cut -d= -f2 | awk '$1 >= 1000' | tr '\n' ' ')
        total=$(echo "$runs" | awk '{s=0; for (i=1;i<=NF;i++) s+=$i; print s}')
        echo "RESULT $side $round $total runs $runs" | tee -a "$LOG"
    done
done
echo "# end load $(cut -d' ' -f1-3 /proc/loadavg) $(date +%H:%M:%S)" | tee -a "$LOG"
