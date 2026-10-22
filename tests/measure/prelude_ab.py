#!/usr/bin/env python3
# Verdict for tests/measure/prelude_ab.sh's raw log (#74). Per page and metric (navigate:
# page create + prelude; touched: the same plus a script reading location and making a
# MutationObserver): the median over rounds of each side's per-process median, and the page
# arena. Noise floor: the 95 % bootstrap interval of the A/A median difference (base2 vs
# base), as a percentage of base. "within noise" when |new - base| is inside it.
#   python3 tests/measure/prelude_ab.py <log>
import random
import re
import statistics
import sys

NAVIGATE = re.compile(r'^RUN (\S+) with prelude\s+(\S+): navigate median ([\d.]+) us.*page arena (\d+) bytes')
TOUCHED = re.compile(r'^RUN (\S+) with prelude\s+(\S+) \+ script using location and MutationObserver: median ([\d.]+) us.*page arena (\d+) bytes')


def interval(left, right, rounds=4000):
    generator = random.Random(74)
    differences = []
    for _ in range(rounds):
        sample_left = [generator.choice(left) for _ in left]
        sample_right = [generator.choice(right) for _ in right]
        differences.append(statistics.median(sample_right) - statistics.median(sample_left))
    differences.sort()
    return differences[int(rounds * 0.025)], differences[int(rounds * 0.975)]


def main():
    values = {}
    arenas = {}
    for line in open(sys.argv[1]):
        for metric, pattern in (('navigate', NAVIGATE), ('touched', TOUCHED)):
            match = pattern.match(line)
            if not match:
                continue
            side, page, value, arena = match.group(1), match.group(2), float(match.group(3)), int(match.group(4))
            values.setdefault((page, metric), {}).setdefault(side, []).append(value)
            arenas[(page, metric, side)] = arena
    for (page, metric), sides in sorted(values.items()):
        base = statistics.median(sides['base'])
        new = statistics.median(sides['new'])
        low, high = interval(sides['base'], sides['base2'])
        floor = max(abs(low), abs(high)) / base * 100
        aa = (statistics.median(sides['base2']) - base) / base * 100
        change = (new - base) / base * 100
        minimum = (min(sides['new']) / min(sides['base']) - 1) * 100
        if abs(change) <= floor:
            verdict = 'within noise (floor +-%.1f %%)' % floor
        else:
            verdict = ('slower' if change > 0 else 'faster') + ' by %.1f %%' % abs(change)
        print(f'{page:20} {metric:8} base {base:8.1f} us  new {new:8.1f} us  median {change:+6.1f} %  min {minimum:+6.1f} %  '
              f'(A/A {aa:+.1f} %, n {len(sides["base"])}/{len(sides["new"])}/{len(sides["base2"])}): {verdict}; '
              f'arena {arenas[(page, metric, "base")]} -> {arenas[(page, metric, "new")]} B')


main()
