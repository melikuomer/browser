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
# Addresses outside libbrowser.so come as "@<absolute>"; the maps copy next to the samples
# file turns them into (library, file offset) so libc's functions get names too. Anything
# unresolvable (JIT code, the JVM's anonymous maps) stays "(outside)".
mappings = []
if os.path.exists(samples_path + ".maps"):
    for line in open(samples_path + ".maps"):
        parts = line.split()
        if len(parts) >= 6 and parts[5].startswith("/") and "x" in parts[1]:
            start, end = (int(value, 16) for value in parts[0].split("-"))
            mappings.append((start, end, int(parts[2], 16), parts[5]))
outside_where = {}
by_library = collections.defaultdict(list)
for address in sorted({a for stack in stacks for a in stack if a.startswith("@")}):
    absolute = int(address[1:], 16)
    for start, end, offset, path in mappings:
        if start <= absolute < end:
            by_library[path].append((address, absolute - start + offset))
            break
def dynamic_symbols(path):
    # Stripped system libraries (libc) still export their functions: nearest exported symbol
    # at or below the offset. Internal variants (__memmove_avx_unaligned_erms) are not
    # exported, so they show as the exported entry below them; good enough to tell memcpy
    # from malloc. Offsets equal addresses for these PIC libraries' text.
    listing = subprocess.run(["nm", "-D", "--defined-only", path], capture_output=True, text=True).stdout
    symbols = sorted((int(parts[0], 16), parts[2]) for parts in (line.split() for line in listing.splitlines())
                     if len(parts) == 3 and parts[1] in "TtWi")
    return [value for value, _ in symbols], [name for _, name in symbols]

for path, entries in by_library.items():
    found = subprocess.run([symbolizer, "--obj=" + path, "--functions=linkage", "--inlining=false"],
                           input="\n".join(hex(offset) for _, offset in entries), capture_output=True, text=True)
    exported = None
    for (address, offset), block in zip(entries, found.stdout.strip().split("\n\n")):
        name = block.split("\n")[0]
        if not name or name == "??":
            if exported is None:
                exported = dynamic_symbols(path)
            index = bisect.bisect_right(exported[0], offset) - 1
            name = exported[1][index] + "?" if index >= 0 else os.path.basename(path)
        outside_where[address] = "(outside) " + name
addresses = sorted({address for stack in stacks for address in stack if address != "-" and not address.startswith("@")})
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
    names = [outside_where.get(address, "(outside)") if address == "-" or address.startswith("@") else where[address][0] for address in stack]
    self_time[names[0]] += 1
    for name in set(names):
        inclusive[name] += 1
    if names[0] == "JS_CallInternal" and stack[0] != "-" and not stack[0].startswith("@"):
        opcode = opcode_of(where[stack[0]][1])
        opcodes[opcode] += 1
        if innermost[stack[0]] != "JS_CallInternal":
            opcode_inlined[(opcode, innermost[stack[0]])] += 1
    caller = next((name for name in names[1:] if name != names[0]), "?")
    leaf_and_caller[(names[0], caller)] += 1

def table(title, counter, limit):
    print(f"\n## {title}\n")
    print("| samples | % of kept | name |")
    print("|---:|---:|---|")
    for name, count in counter.most_common(limit):
        label = name if isinstance(name, str) else " <- ".join(name)
        print(f"| {count} | {100.0 * count / total:.1f} | {label} |")

print(f"{header}; {total} samples kept (one phase: BROWSER_SAMPLE_PHASE, default js)")
table("Self time by function (leaf PC)", self_time, 40)
table("Inclusive time (function anywhere in the sampled frames, depth <= 6)", inclusive, 30)
table("JS_CallInternal self time by opcode", opcodes, 30)
table("JS_CallInternal opcode -> helper inlined at the sampled PC", opcode_inlined, 30)
table("Leaf <- nearest different caller", leaf_and_caller, 40)
