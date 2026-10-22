#!/usr/bin/env bash
# A/B of raster.c (#70): the same bench (tests/measure/raster_bench.c) built twice with clang
# -O2 (zig cc), raster.c from a commit (A) against the working tree (B), run A B A B so A1/A2
# give the noise floor under the current load. Prints per fixture and size the four top-frame
# medians, A/A and B/B spreads, B vs A, and the conservative figure (slowest B median against
# the fastest A median) that the report quotes when the floor is large.
#   tests/measure/raster-ab.sh <commit for A> [runs]      default 21
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
source "$HOME/tools/env.sh"
BASE=$1
RUNS=${2:-21}
BUILD=$ROOT/out/measure
mkdir -p "$BUILD"
git -C "$ROOT" show "$BASE:src/c/raster.c" > "$BUILD/raster_A.c"
SOURCES=$(for name in arena html_tokenizer html_tree dom layout selector form image css style; do echo "$ROOT/src/c/$name.c"; done)
for side in A B; do
    raster=$([ $side = A ] && echo "$BUILD/raster_A.c" || echo "$ROOT/src/c/raster.c")
    timeout 600 cc -O2 -g -D_GNU_SOURCE -funsigned-char -Wall -Wextra -Werror -I"$ROOT/src/c" -I"$ROOT/tests" \
        "$ROOT/tests/measure/raster_bench.c" $SOURCES "$raster" -lm -o "$BUILD/raster_bench_$side"
done
SITES="hackernews github wikipedia dotnet google-home kagi kagi-serp marginalia wikipedia-portal"
RAW=$BUILD/raster-ab-raw.txt
echo "(A = raster.c at $BASE, B = working tree $(git -C "$ROOT" rev-parse --short HEAD)$(git -C "$ROOT" diff --quiet || echo +dirty); clang -O2; $RUNS runs; order A B A B)" | tee "$RAW"
for round in 1 2; do
    for side in A B; do
        echo "==== $side round $round, load $(cut -d' ' -f1-3 /proc/loadavg)" | tee -a "$RAW"
        timeout 1200 "$BUILD/raster_bench_$side" "$ROOT/tests/fixtures/sites" "$ROOT/out/fonts" "$RUNS" $SITES >> "$RAW"
    done
done
python3 - "$RAW" <<'PY'
import re, sys
text = open(sys.argv[1]).read()
data = {}
for run in re.split(r'^==== ', text, flags=re.M)[1:]:
    parts = run.splitlines()[0].split()
    key = parts[0] + parts[2].rstrip(',')
    config = None
    for line in run.splitlines():
        m = re.match(r'== viewport (\S+) CSS px at (\S+) ', line)
        if m:
            config = f"{m.group(1)}@{m.group(2)}"
            continue
        m = re.match(r'(\S+)\s+\d+ items, page\s+\d+ px \| top frame\s+([\d.]+) ms.*?(\d+) culled.*sweep\s+\d+ frames median\s+([\d.]+) ms', line)
        if m and config:
            data.setdefault((config, m.group(1)), {})[key] = (float(m.group(2)), int(m.group(3)), float(m.group(4)))
print(f"{'config':16} {'site':17} {'A1':>7} {'A2':>7} {'B1':>7} {'B2':>7} {'A/A':>6} {'B/B':>6} {'B vs A':>7} {'conservative':>12}")
for (config, site), r in data.items():
    a1, a2, b1, b2 = (r[k][0] for k in ('A1', 'A2', 'B1', 'B2'))
    floor_a = abs(a1 - a2) / ((a1 + a2) / 2) * 100
    floor_b = abs(b1 - b2) / ((b1 + b2) / 2) * 100
    change = ((b1 + b2) / (a1 + a2) - 1) * 100
    conservative = (max(b1, b2) / min(a1, a2) - 1) * 100
    print(f"{config:16} {site:17} {a1:7.3f} {a2:7.3f} {b1:7.3f} {b2:7.3f} {floor_a:5.1f}% {floor_b:5.1f}% {change:+6.1f}% {conservative:+11.1f}%")
PY
