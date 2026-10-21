#!/usr/bin/env python3
"""Symbolizes sampler.c's output: self and inclusive time per function, and per opcode inside
JS_CallInternal (a PC's source line mapped to the CASE(OP_...) above it in quickjs.c).
   sample.py <libbrowser.so> <samples file> <quickjs.c>"""
import bisect
import collections
import os
import re
import subprocess
import sys

library, samples_path, quickjs_c = sys.argv[1:4]
symbolizer = os.path.expanduser("~/tools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer")
lines = open(samples_path).read().splitlines()
header = lines[0]
stacks = [line.split() for line in lines[1:] if line]
addresses = sorted({address for stack in stacks for address in stack if address != "-"})
# One symbolizer run for every distinct address, inlined frames included: the last frame is
# the function the PC was compiled into (and its line is the call site of what was inlined
# there, which is what maps a PC to its opcode); the first is the innermost inlined function.
result = subprocess.run([symbolizer, "--obj=" + library, "--inlining=true", "--functions=linkage"],
                        input="\n".join("0x" + address for address in addresses), capture_output=True, text=True, check=True)
blocks = result.stdout.strip().split("\n\n")
where = {}
innermost = {}
for address, block in zip(addresses, blocks):
    parts = block.strip().split("\n")
    if len(parts) < 2:
        where[address] = ("?", "?")
        innermost[address] = "?"
        continue
    where[address] = (parts[-2], parts[-1])
    innermost[address] = parts[0]

# Opcode labels in JS_CallInternal: line numbers of CASE(OP_x) in quickjs.c.
case_lines = []
case_names = []
for number, text in enumerate(open(quickjs_c, encoding="utf-8", errors="replace"), 1):
    for match in re.finditer(r"CASE\((OP_\w+)\)", text):
        case_lines.append(number)
        case_names.append(match.group(1))

def opcode_of(location):
    match = re.match(r".*quickjs\.c:(\d+)", location)
    if not match:
        return "?"
    line = int(match.group(1))
    index = bisect.bisect_right(case_lines, line) - 1
    return case_names[index] if index >= 0 else "(prologue)"

total = len(stacks)
self_time = collections.Counter()
inclusive = collections.Counter()
opcodes = collections.Counter()
opcode_inlined = collections.Counter()
leaf_and_caller = collections.Counter()
for stack in stacks:
    names = [where[address][0] if address != "-" else "(outside)" for address in stack]
    self_time[names[0]] += 1
    for name in set(names):
        inclusive[name] += 1
    if names[0] == "JS_CallInternal" and stack[0] != "-":
        opcode = opcode_of(where[stack[0]][1])
        opcodes[opcode] += 1
        if innermost[stack[0]] != "JS_CallInternal":
            opcode_inlined[(opcode, innermost[stack[0]])] += 1
    caller = next((name for name in names[1:] if name != names[0]), "?")
    leaf_and_caller[(names[0], caller)] += 1

def table(title, counter, limit):
    print(f"\n## {title}\n")
    print("| samples | % of JS | name |")
    print("|---:|---:|---|")
    for name, count in counter.most_common(limit):
        label = name if isinstance(name, str) else " <- ".join(name)
        print(f"| {count} | {100.0 * count / total:.1f} | {label} |")

print(f"{header}; {total} samples kept (JS phase only)")
table("Self time by function (leaf PC)", self_time, 40)
table("Inclusive time (function anywhere in the sampled frames, depth <= 6)", inclusive, 30)
table("JS_CallInternal self time by opcode", opcodes, 30)
table("JS_CallInternal opcode -> helper inlined at the sampled PC", opcode_inlined, 30)
table("Leaf <- nearest different caller", leaf_and_caller, 40)
