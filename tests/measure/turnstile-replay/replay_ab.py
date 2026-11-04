#!/usr/bin/env python3
# Verdict for replay_ab.sh: median and min of B/A, with the A/A floor (95 % bootstrap interval of
# median(A2) - median(A), as % of A). Optional second argument: index of a single run to judge
# instead of the total (0 = first >= 1 s run).
import random, statistics, sys
def interval(left, right, rounds=4000):
    g = random.Random(165)
    d = []
    for _ in range(rounds):
        l = [g.choice(left) for _ in left]
        r = [g.choice(right) for _ in right]
        d.append(statistics.median(r) - statistics.median(l))
    d.sort()
    return d[int(rounds * 0.025)], d[int(rounds * 0.975)]
which = int(sys.argv[2]) if len(sys.argv) > 2 else None
sides = {}
for line in open(sys.argv[1]):
    f = line.split()
    if not f or f[0] != 'RESULT':
        continue
    runs = []
    for x in f[5:]:
        try:
            runs.append(float(x))
        except ValueError:
            break
    value = float(f[3]) if which is None else (runs[which] if len(runs) > which else None)
    if value:
        sides.setdefault(f[1], []).append(value)
a, b, a2 = sides['A'], sides['B'], sides['A2']
ma = statistics.median(a)
lo, hi = interval(a, a2)
floor = max(abs(lo), abs(hi)) / ma * 100
aa = (statistics.median(a2) - ma) / ma * 100
change = (statistics.median(b) - ma) / ma * 100
minchange = (min(b) - min(a)) / min(a) * 100
verdict = 'within noise' if abs(change) <= floor else ('faster by %.1f %%' % -change if change < 0 else 'slower by %.1f %%' % change)
print('metric %s: A median %.0f ms (min %.0f), B median %.0f ms (min %.0f), A2 median %.0f; B/A median %.3f (%+.1f %%), min %.3f (%+.1f %%); '
      'A/A %+.1f %%, floor +-%.1f %%; n %d/%d/%d: %s' % ('total' if which is None else 'run %d' % which, ma, min(a), statistics.median(b),
      min(b), statistics.median(a2), statistics.median(b) / ma, change, min(b) / min(a), minchange, aa, floor, len(a), len(b), len(a2), verdict))
