#!/usr/bin/env python3
# Verdict for tests/measure/layout_ab.sh's raw log (#66). Per site and metric (layout,
# style, style+layout): the median over rounds of each side's per-process median. Noise
# floor: the 95 % bootstrap interval of the A/A median difference (base2 vs base), as a
# percentage of base. "within noise" when new - base is no more than that floor. Exit
# status 1 when the gate site's layout is outside it.
#   python3 tests/measure/layout_ab.py <log> [gate site, default hackernews]
import random
import re
import statistics
import sys

LINE = re.compile(r'^RUN (\S+) (\S+) .*style\+layout median\s+([\d.]+) us.*style median\s+([\d.]+) us \| layout median\s+([\d.]+) us')


def interval(left, right, rounds=4000):
    generator = random.Random(66)
    differences = []
    for _ in range(rounds):
        sample_left = [generator.choice(left) for _ in left]
        sample_right = [generator.choice(right) for _ in right]
        differences.append(statistics.median(sample_right) - statistics.median(sample_left))
    differences.sort()
    return differences[int(rounds * 0.025)], differences[int(rounds * 0.975)]


def main():
    gate = sys.argv[2] if len(sys.argv) > 2 else 'hackernews'
    values = {}
    for line in open(sys.argv[1]):
        match = LINE.match(line)
        if not match:
            continue
        side, site = match.group(1), match.group(2)
        total, style, layout = float(match.group(3)), float(match.group(4)), float(match.group(5))
        for metric, value in (('layout', layout), ('style', style), ('total', total)):
            values.setdefault((site, metric), {}).setdefault(side, []).append(value)
    # A log cut short (the bench killed, or a SIGPIPE from `| head`) has no rows for the gate
    # site; without this the loop below never sets failed and the gate printed PASS (#98).
    failed = (gate, 'layout') not in values
    for (site, metric), sides in values.items():
        base = statistics.median(sides['base'])
        low, high = interval(sides['base'], sides['base2'])
        floor = max(abs(low), abs(high)) / base * 100
        aa = (statistics.median(sides['base2']) - base) / base * 100
        change = (statistics.median(sides['new']) - base) / base * 100
        verdict = 'within noise' if change <= floor else 'SLOWER'
        if site == gate and metric == 'layout' and verdict != 'within noise':
            failed = True
        print(f'{site:12} {metric:7} base {base:9.1f} us  new {statistics.median(sides["new"]):9.1f} us  {change:+6.1f} %  '
              f'(A/A {aa:+.1f} %, floor +-{floor:.1f} %, n {len(sides["base"])}/{len(sides["new"])}/{len(sides["base2"])}): {verdict}')
    print(f'gate {gate} layout: {"FAIL" if failed else "PASS"}')
    sys.exit(1 if failed else 0)


main()
