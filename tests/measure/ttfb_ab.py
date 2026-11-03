# Verdict for ttfb_ab.sh's log: per host, medians and minimums per side, B/A, and the A/A floor
# (A2 vs A) as a 95 % bootstrap interval of the median ratio.
import random
import statistics
import sys

unit = sys.argv[2] if len(sys.argv) > 2 else "ms"
rows = {}
for line in open(sys.argv[1]):
    if line.startswith("#"):
        continue
    side, round_index, host, milliseconds, status = line.split()
    rows.setdefault(host, {}).setdefault(side, []).append((float(milliseconds), status))

def bootstrap_ratio(first, second, draws=2000):
    generator = random.Random(149)
    ratios = []
    for _ in range(draws):
        a = [generator.choice(first) for _ in first]
        b = [generator.choice(second) for _ in second]
        ratios.append(statistics.median(b) / statistics.median(a))
    ratios.sort()
    return ratios[int(draws * 0.025)], ratios[int(draws * 0.975)]

for host, sides in rows.items():
    values = {side: [value for value, _ in samples] for side, samples in sides.items()}
    errors = {side: sum(1 for _, status in samples if status != "ok") for side, samples in sides.items()}
    a, b, a2 = values["A"], values["B"], values["A2"]
    low, high = bootstrap_ratio(a, a2)
    print(f"{host}: n A {len(a)} B {len(b)} A2 {len(a2)}; errors A {errors['A']} B {errors['B']} A2 {errors['A2']}")
    print(f"  median A {statistics.median(a):.0f} {unit}  B {statistics.median(b):.0f} {unit}  A2 {statistics.median(a2):.0f} {unit}")
    print(f"  min    A {min(a):.0f} {unit}  B {min(b):.0f} {unit}  A2 {min(a2):.0f} {unit};  max A {max(a):.0f}  B {max(b):.0f}  A2 {max(a2):.0f}")
    print(f"  B/A median {statistics.median(b) / statistics.median(a):.3f}  min {min(b) / min(a):.3f}")
    print(f"  A/A floor (A2/A median, 95 % bootstrap) {low:.3f} .. {high:.3f}  = {100 * (low - 1):+.1f} % .. {100 * (high - 1):+.1f} %")
