# Verdict for tests/measure/chrome_ab.sh's log: median ns per chrome_build, B/A and A2/A (the
# noise floor) as ratios of the per-round medians and of the minimums.
import re
import statistics
import sys

sides = {"a": [], "b": [], "a2": []}
for line in open(sys.argv[1]):
    match = re.match(r"RUN (a2|a|b) \d+ chrome_build median_ns ([\d.]+) min_ns ([\d.]+)", line)
    if match:
        sides[match.group(1)].append((float(match.group(2)), float(match.group(3))))
medians = {side: statistics.median(m for m, _ in rows) for side, rows in sides.items()}
minimums = {side: min(n for _, n in rows) for side, rows in sides.items()}
print("n per side: %s" % {side: len(rows) for side, rows in sides.items()})
print("median ns: A %.1f  B %.1f  A2 %.1f" % (medians["a"], medians["b"], medians["a2"]))
print("min ns:    A %.1f  B %.1f  A2 %.1f" % (minimums["a"], minimums["b"], minimums["a2"]))
print("B/A median %.3f, min %.3f; floor A2/A median %.3f, min %.3f" % (medians["b"] / medians["a"], minimums["b"] / minimums["a"],
                                                                     medians["a2"] / medians["a"], minimums["a2"] / minimums["a"]))
