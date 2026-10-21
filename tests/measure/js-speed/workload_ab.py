#!/usr/bin/env python3
"""Summarizes workload_ab.sh output: per suite and side, the iteration totals after the first
of each process, min and median, and B/A of each."""
import collections
import statistics
import sys

totals = collections.defaultdict(list)
for line in open(sys.argv[1]):
    if not line.startswith("RESULT "):
        continue
    parts = line.split()
    suite, side = parts[1], parts[2]
    if "totals" not in parts:
        print("missing result:", line.strip())
        continue
    values = [float(value) for value in parts[parts.index("totals") + 1:]]
    totals[(suite, side)].extend(values[1:])
print("| suite | A min | A median | B min | B median | B/A min | B/A median | n per side |")
print("|---|---:|---:|---:|---:|---:|---:|---:|")
for suite in sorted({suite for suite, _ in totals}):
    a = totals[(suite, "A")]
    b = totals[(suite, "B")]
    if not a or not b:
        continue
    print(f"| {suite} | {min(a):.1f} | {statistics.median(a):.1f} | {min(b):.1f} | {statistics.median(b):.1f} | "
          f"{min(b) / min(a):.3f} | {statistics.median(b) / statistics.median(a):.3f} | {len(a)}/{len(b)} |")
