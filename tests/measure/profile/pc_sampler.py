#!/usr/bin/env python3
# Symbolizes pc_sampler.c's output (#66): self samples per function, inlined functions charged
# to themselves (addr2line -a -i: after each address, the first frame is the innermost). With two runs it prints both
# side by side, sorted by the change, in microseconds per frame when --frames is given. A samples
# argument may be several files joined with commas (repeated runs of one binary, summed).
#   python3 tests/measure/profile/pc_sampler.py <binary> <samples> [<binary2> <samples2>] [--frames N] [--interval-us 100] [--top 40]
#       [--lines function,function]   (those functions by source line)
import argparse
import collections
import subprocess


by_line = set()


def symbolize(binary, path):
    counts = {}
    total = 0
    lines = [line for one in path.split(',') for line in open(one)]
    for line in lines:
        if line.startswith('#'):
            if line.startswith('# samples'):
                total += int(line.split()[2])
            continue
        address, count = line.split()
        counts[address] = counts.get(address, 0) + int(count)
    addresses = list(counts)
    functions = collections.Counter()
    for start in range(0, len(addresses), 2000):
        chunk = addresses[start:start + 2000]
        # -a prints each address before its frames; -i gives the inline chain, innermost first.
        output = subprocess.run(['addr2line', '-a', '-f', '-i', '-C', '-e', binary] + ['0x' + a for a in chunk], capture_output=True,
                                text=True).stdout.split('\n')
        current = None
        take_next = False
        take_location = False
        for line in output:
            if line.startswith('0x'):
                current = format(int(line, 16), 'x')
                take_next = True
                continue
            if current is not None and take_next:
                function_name = line
                take_next = False
                take_location = True
                continue
            if current is not None and take_location:
                # By function, or by function and source line for the --lines functions.
                key = function_name
                if function_name in by_line:
                    key = function_name + ' ' + line.split('/')[-1].split(' ')[0]
                functions[key] += counts[current]
                take_location = False
    return functions, total


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('runs', nargs='+')
    parser.add_argument('--frames', type=float, default=0)
    parser.add_argument('--interval-us', type=float, default=100)
    parser.add_argument('--top', type=int, default=40)
    parser.add_argument('--lines', default='', help='comma-separated functions to break down by source line')
    arguments = parser.parse_args()
    by_line.update(name for name in arguments.lines.split(',') if name)
    pairs = [(arguments.runs[i], arguments.runs[i + 1]) for i in range(0, len(arguments.runs), 2)]
    results = [symbolize(binary, path) for binary, path in pairs]
    scale = arguments.interval_us / arguments.frames if arguments.frames else 1
    unit = 'us/frame' if arguments.frames else 'samples'
    for (binary, path), (functions, total) in zip(pairs, results):
        print(f'{binary}: {total} samples, {sum(functions.values())} in the executable ({sum(functions.values()) * scale:.1f} {unit})')
    if len(results) == 1:
        for name, count in results[0][0].most_common(arguments.top):
            print(f'{count * scale:10.2f} {unit}  {name}')
        return
    first, second = results[0][0], results[1][0]
    names = set(first) | set(second)
    rows = sorted(names, key=lambda name: -abs(second[name] - first[name]))
    print(f'{"change":>10} {"first":>10} {"second":>10}  ({unit})')
    for name in rows[:arguments.top]:
        print(f'{(second[name] - first[name]) * scale:+10.2f} {first[name] * scale:10.2f} {second[name] * scale:10.2f}  {name}')


main()
