#!/usr/bin/env python3
# Verdict for tests/measure/atob_ab.sh's raw log (#154): the median over rounds of each side's
# per-process median atob time, new/base and min/min, and the noise floor: the 95 % bootstrap
# interval of the A/A median difference (base2 vs base) as a percentage of base.
#   python3 tests/measure/atob_ab.py <log>
import random
import re
import statistics
import sys

LINE = re.compile(r'^RUN (\S+) atob (\d+) KB: median ([\d.]+) us \(min ([\d.]+)')


def interval(left, right, rounds=4000):
    generator = random.Random(154)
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
        medians.setdefault(match.group(1), []).append(float(match.group(3)))
        minimums.setdefault(match.group(1), []).append(float(match.group(4)))
base = statistics.median(medians['base'])
new = statistics.median(medians['new'])
low, high = interval(medians['base'], medians['base2'])
print('rounds: base %d, new %d, base2 %d' % (len(medians['base']), len(medians['new']), len(medians['base2'])))
print('median of medians: base %.1f us, new %.1f us, base2 %.1f us' % (base, new, statistics.median(medians['base2'])))
print('new/base %.4f, min/min %.4f; A/A floor [%+.1f %%, %+.1f %%] of base' % (new / base, min(minimums['new']) / min(minimums['base']), 100 * low / base, 100 * high / base))
effect = new - base
print('verdict:', 'within noise' if low <= effect <= high else ('faster by %.1f %%' % (-100 * effect / base) if effect < 0 else 'slower by %.1f %%' % (100 * effect / base)))
