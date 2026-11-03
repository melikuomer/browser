#!/usr/bin/env python3
# Verdict for tests/measure/console_ab.sh's raw log (#162), per workload: the median over rounds
# of each side's per-process median, new/base and min/min, and the noise floor: the 95 %
# bootstrap interval of the A/A median difference (base2 vs base) as a percentage of base.
#   python3 tests/measure/console_ab.py <log>
import random
import re
import statistics
import sys

LINE = re.compile(r'^RUN (\S+) console (\S+) (\d+): median ([\d.]+) us \(min ([\d.]+)')


def interval(left, right, rounds=4000):
    generator = random.Random(162)
    differences = []
    for _ in range(rounds):
        sample_left = [generator.choice(left) for _ in left]
        sample_right = [generator.choice(right) for _ in right]
        differences.append(statistics.median(sample_right) - statistics.median(sample_left))
    differences.sort()
    return differences[int(rounds * 0.025)], differences[int(rounds * 0.975)]


medians = {}
minimums = {}
for line in open(sys.argv[1]):
    match = LINE.match(line)
    if match:
        key = (match.group(2), match.group(1))
        medians.setdefault(key, []).append(float(match.group(4)))
        minimums.setdefault(key, []).append(float(match.group(5)))
for workload in sorted({key[0] for key in medians}):
    base_runs = medians[(workload, 'base')]
    base = statistics.median(base_runs)
    new = statistics.median(medians[(workload, 'new')])
    low, high = interval(base_runs, medians[(workload, 'base2')])
    print('%s: rounds base %d, new %d, base2 %d' % (workload, len(base_runs), len(medians[(workload, 'new')]), len(medians[(workload, 'base2')])))
    print('  median of medians: base %.1f us, new %.1f us, base2 %.1f us' % (base, new, statistics.median(medians[(workload, 'base2')])))
    print('  new/base %.4f, min/min %.4f; A/A floor [%+.1f %%, %+.1f %%] of base' %
          (new / base, min(minimums[(workload, 'new')]) / min(minimums[(workload, 'base')]), 100 * low / base, 100 * high / base))
    effect = new - base
    verdict = 'within noise' if low <= effect <= high else ('faster by %.1f %%' % (-100 * effect / base) if effect < 0 else 'slower by %.1f %%' % (100 * effect / base))
    print('  verdict:', verdict)
