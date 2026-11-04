# #165: sampler.c output -> self time by function (innermost, inlined counted as itself), and for
# samples whose outermost frame is JS_CallInternal, by the opcode CASE that encloses the line.
#   python3 symbolize.py BINARY SAMPLES QUICKJS_C [--thread core|all]
import collections, re, subprocess, sys
binary, samples_path, quickjs_c = sys.argv[1:4]
lines = [l.split() for l in open(samples_path)]
by_tid = collections.Counter(t for t, _ in lines)
core = by_tid.most_common(1)[0][0]
pcs = [int(pc, 16) for t, pc in lines if t == core]
regions = []
for l in open(samples_path + '.maps'):
    f = l.split()
    lo, hi = (int(x, 16) for x in f[0].split('-'))
    regions.append((lo, hi, int(f[2], 16), f[5] if len(f) > 5 else '[anon]'))
base = 0  # non-PIE executable (zig cc): PCs are link-time addresses
inside = collections.Counter()
outside = collections.Counter()
for pc in pcs:
    for lo, hi, off, name in regions:
        if lo <= pc < hi:
            if name.endswith(binary.rsplit('/', 1)[1]):
                inside[pc - base] += 1
            else:
                outside[name.rsplit('/', 1)[-1]] += 1
            break
addresses = sorted(inside)
out = subprocess.run(['addr2line', '-f', '-i', '-e', binary] + ['%x' % a for a in addresses] + ['0'], capture_output=True, text=True).stdout.split('\n')
# addr2line -i prints frames per address with no separator; feed with a sentinel instead.
info = {}
proc = subprocess.Popen(['addr2line', '-f', '-i', '-a', '-e', binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
text = proc.communicate('\n'.join('%x' % a for a in addresses) + '\n')[0]
current = None
for line in text.split('\n'):
    if line.startswith('0x'):
        current = int(line, 16)
        info[current] = []
    elif line and current is not None:
        info[current].append(line)
source = open(quickjs_c).read().split('\n')
case_of_line = {}
last_case = None
for number, text_line in enumerate(source, 1):
    m = re.search(r'CASE\((OP_\w+)\)', text_line)
    if m:
        last_case = m.group(1)
    case_of_line[number] = last_case
total = len(pcs)
self_fn = collections.Counter()
opcode = collections.Counter()
for address, n in inside.items():
    frames = info.get(address, [])
    pairs = [(frames[i], frames[i + 1]) for i in range(0, len(frames) - 1, 2)]
    if not pairs:
        continue
    self_fn[pairs[0][0]] += n
    outer_fn, outer_loc = pairs[-1]
    if outer_fn == 'JS_CallInternal' and 'quickjs.c' in outer_loc:
        m = re.search(r':(\d+)', outer_loc)
        number = int(m.group(1)) if m else 0
        opcode[case_of_line.get(number) or 'entry/exit (before first CASE)'] += n
    else:
        opcode['(outside JS_CallInternal) ' + outer_fn] += 0
for name, n in outside.items():
    self_fn['[' + name + ']'] += n
print('core thread %s: %d samples of %d' % (core, total, len(lines)))
print('-- self (innermost function, inlined counted as itself)')
for name, n in self_fn.most_common(40):
    print('%6.2f %%  %5d  %s' % (100.0 * n / total, n, name))
print('-- samples with JS_CallInternal outermost, by enclosing CASE (inlined helpers included)')
for name, n in opcode.most_common(45):
    if n:
        print('%6.2f %%  %5d  %s' % (100.0 * n / total, n, name))
