#!/usr/bin/env python3
# Verdict for tests/measure/resize_ab.sh's raw log (#128). Per site and part (frame, style,
# layout, paint; each the mean step of one sweep): the median over rounds per side. Noise
# floor: the 95 % bootstrap interval of the A/A median difference (base2 vs base) as a
# percentage of base. "faster/slower by X %" only outside that floor, else "within noise".
#   python3 tests/measure/resize_ab.py <log>
import random
import re
import statistics
import sys

LINE = re.compile(r'^RUN (\S+) SWEEP (\S+) .*frame median\s+([\d.]+) us mean\s+([\d.]+) us.*style median\s+([\d.]+) mean\s+([\d.]+) \|'
                  r' layout median\s+([\d.]+) mean\s+([\d.]+) \| paint median\s+([\d.]+) mean\s+([\d.]+)')


def interval(left, right, rounds=4000):
    generator = random.Random(128)
    differences = []
    for _ in range(rounds):
        sample_left = [generator.choice(left) for _ in left]
        sample_right = [generator.choice(right) for _ in right]
        differences.append(statistics.median(sample_right) - statistics.median(sample_left))
    differences.sort()
    return differences[int(rounds * 0.025)], differences[int(rounds * 0.975)]


values = {}
for line in open(sys.argv[1]):
    match = LINE.match(line)
    if not match:
        continue
    side, site = match.group(1), match.group(2)
    parts = {'frame median': match.group(3), 'frame mean': match.group(4), 'style mean': match.group(6),
             'layout mean': match.group(8), 'paint mean': match.group(10)}
    for part, value in parts.items():
        values.setdefault((site, part), {}).setdefault(side, []).append(float(value))
for (site, part), sides in values.items():
    if not all(key in sides for key in ('base', 'new', 'base2')):
        continue
    base = statistics.median(sides['base'])
    new = statistics.median(sides['new'])
    low, high = interval(sides['base'], sides['base2'])
    floor = max(abs(low), abs(high)) / base * 100
    aa = (statistics.median(sides['base2']) - base) / base * 100
    change = (new - base) / base * 100
    minimum = (min(sides['new']) - min(sides['base'])) / min(sides['base']) * 100
    if abs(change) <= floor:
        verdict = f'within noise (floor +-{floor:.1f} %)'
    else:
        verdict = f'{"faster" if change < 0 else "slower"} by {abs(change):.1f} %'
    print(f'{site:18} {part:12} base {base:9.1f} us  new {new:9.1f} us  {change:+6.1f} %  min {minimum:+6.1f} %  '
          f'(A/A {aa:+.1f} %, floor +-{floor:.1f} %, n {len(sides["base"])}/{len(sides["new"])}/{len(sides["base2"])}): {verdict}')
