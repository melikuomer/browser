#!/usr/bin/env python3
"""Symbolizes timing.c's per-binding table (onload.c writes it to $BROWSER_BINDING_OUT at exit):
calls, self ms, inclusive ms and ns per call for every browser C function QuickJS called.
   bindings.py <libbrowser.so> <bindings file> [limit]"""
import os
import subprocess
import sys

library, path = sys.argv[1:3]
limit = int(sys.argv[3]) if len(sys.argv) > 3 else 40
symbolizer = os.path.expanduser("~/tools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer")
lines = open(path).read().splitlines()
base = int(lines[0].split()[2], 16)
rows = []
for line in lines[1:]:
    address, calls, self_ms, inclusive_ms = line.split()
    rows.append((int(address, 16) - base, int(calls), float(self_ms), float(inclusive_ms)))
result = subprocess.run([symbolizer, "--obj=" + library, "--functions=linkage", "--inlining=false"],
                        input="\n".join(hex(row[0]) for row in rows), capture_output=True, text=True, check=True)
names = [block.split("\n")[0] for block in result.stdout.strip().split("\n\n")]
total_calls = sum(row[1] for row in rows)
total_self = sum(row[2] for row in rows)
print(f"{len(rows)} bindings called, {total_calls} calls, {total_self:.1f} ms self time in bindings")
print("\n| calls | self ms | % of binding self | inclusive ms | self ns/call | binding |")
print("|---:|---:|---:|---:|---:|---|")
for row, name in sorted(zip(rows, names), key=lambda pair: -pair[0][2])[:limit]:
    print(f"| {row[1]} | {row[2]:.1f} | {100 * row[2] / total_self:.1f} | {row[3]:.1f} | {1e6 * row[2] / row[1]:.0f} | {name} |")
