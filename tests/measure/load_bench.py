#!/usr/bin/env python3
# Verdict for tests/measure/load_bench.sh's log: per site and metric, the A/A floor (A2 vs A) as
# a 95 % bootstrap interval of the median difference in % of A, and the effect B vs A as the
# median ratio and the min ratio, with the wording the ab-measure method asks for.
#   python3 tests/measure/load_bench.py <log>
import random
import re
import statistics
import sys

rows = {}
jni = {}
for line in open(sys.argv[1], encoding="utf-8"):
    match = re.match(r"^(A2|A|B) (\d+) RESULT (\S+) (.*)$", line.strip())
    if not match:
        continue
    side, _, site, rest = match.groups()
    fields = rest.split()
    values = {fields[index]: float(fields[index + 1]) for index in range(0, len(fields) - 1, 2)}
    for metric in ("first_paint_ms", "complete_ms"):
        rows.setdefault((site, metric), {}).setdefault(side, []).append(values[metric])
    jni.setdefault(site, {})[side] = values


def bootstrap(a, b, trials=2000):
    random.seed(67)
    differences = []
    for _ in range(trials):
        sample_a = [random.choice(a) for _ in a]
        sample_b = [random.choice(b) for _ in b]
        differences.append(statistics.median(sample_b) - statistics.median(sample_a))
    differences.sort()
    return differences[int(0.025 * trials)], differences[int(0.975 * trials)]


print("| site | metric | A median | B median | B/A median | B/A min | A/A floor (95 %) | verdict |")
print("|---|---|---:|---:|---:|---:|---:|---|")
for (site, metric), sides in rows.items():
    a = sides.get("A", [])
    b = sides.get("B", [])
    a2 = sides.get("A2", [])
    if not a or not b or not a2:
        continue
    median_a = statistics.median(a)
    low, high = bootstrap(a, a2)
    floor = max(abs(low), abs(high)) / median_a * 100
    ratio = statistics.median(b) / median_a
    minimum = min(b) / min(a)
    effect = (ratio - 1) * 100
    if floor > 20:
        verdict = "floor > 20 %%: slowest B vs fastest A %.0f %%" % ((max(b) / min(a) - 1) * 100)
    elif abs(effect) <= floor:
        verdict = "within noise (floor ±%.1f %%)" % floor
    else:
        verdict = ("faster by %.1f %%" % -effect) if effect < 0 else ("slower by %.1f %%" % effect)
    print("| %s | %s | %.2f | %.2f | %.3f | %.3f | ±%.1f %% | %s |" % (site, metric, median_a, statistics.median(b), ratio, minimum, floor, verdict))
print()
print("| site | JNI before (first paint / complete / settled) | JNI after (first paint / complete / settled) |")
print("|---|---:|---:|")
for site, sides in jni.items():
    a = sides.get("A")
    b = sides.get("B")
    if a and b:
        print("| %s | %d / %d / %d | %d / %d / %d |" % (site, a["jni_first_paint"], a["jni_complete"], a.get("jni_settled", 0), b["jni_first_paint"],
                                                        b["jni_complete"], b["jni_settled"]))

# Across sites: the geometric mean of the per-site median ratios, B/A against the A/A ratio
# A2/A, each with a 95 % bootstrap interval over rounds (rounds resampled together, so a round
# that was slow for every side stays one draw). Per-site floors on a loaded 2-core VM are wide;
# twelve sites moving together are not.
import math


def geomean_ratio(rows_by_site, numerator, trials=2000):
    sites = [site for site in rows_by_site if all(rows_by_site[site].get(side) for side in ("A", "B", "A2"))]
    rounds = min(len(rows_by_site[site][side]) for site in sites for side in ("A", "B", "A2"))

    def value(indices):
        logs = []
        for site in sites:
            a = [rows_by_site[site]["A"][index] for index in indices]
            b = [rows_by_site[site][numerator][index] for index in indices]
            logs.append(math.log(statistics.median(b) / statistics.median(a)))
        return math.exp(sum(logs) / len(logs))

    random.seed(670)
    draws = sorted(value([random.randrange(rounds) for _ in range(rounds)]) for _ in range(trials))
    return value(list(range(rounds))), draws[int(0.025 * trials)], draws[int(0.975 * trials)], len(sites), rounds


print()
print("| metric | B/A geomean [95 %] | A2/A geomean [95 %] (the floor) | sites B < A | sites A2 < A | sites, rounds |")
print("|---|---:|---:|---:|---:|---|")
for metric in ("first_paint_ms", "complete_ms"):
    by_site = {site: sides for (site, which), sides in rows.items() if which == metric}
    effect = geomean_ratio(by_site, "B")
    floor = geomean_ratio(by_site, "A2")
    below_b = sum(1 for sides in by_site.values() if statistics.median(sides["B"]) < statistics.median(sides["A"]))
    below_a2 = sum(1 for sides in by_site.values() if statistics.median(sides["A2"]) < statistics.median(sides["A"]))
    print("| %s | %.3f [%.3f, %.3f] | %.3f [%.3f, %.3f] | %d | %d | %d, %d |" % (metric, effect[0], effect[1], effect[2], floor[0], floor[1], floor[2],
                                                                           below_b, below_a2, effect[3], effect[4]))
