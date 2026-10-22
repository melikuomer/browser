#!/usr/bin/env python3
# Verdict for tests/measure/script_cache_first_visit.sh's raw log (#65). Per workload: the
# JS-thread script time (compile + cache read + cache write) of each configuration, medians.
# Noise floor: the 95 % bootstrap interval of the median difference between the two no-cache
# sides (A/A), as a percentage of the no-cache median; the largest difference these runs can
# not tell from zero. First visit passes when visit 1 is slower than no-cache (side a) by no
# more than that floor. Exit status 1 when any workload fails: this is the red test.
#   python3 tests/measure/script_cache_first_visit.py <log>
import random
import re
import statistics
import sys

LINE = re.compile(r'^RUN (\S+) (\S+) scripts: compile ([\d.]+) ms in (\d+), cache read ([\d.]+) ms in (\d+) hits, cache write ([\d.]+) ms in (\d+)')


def median_difference_interval(left, right, rounds=4000):
    generator = random.Random(65)
    differences = []
    for _ in range(rounds):
        sample_left = [generator.choice(left) for _ in left]
        sample_right = [generator.choice(right) for _ in right]
        differences.append(statistics.median(sample_right) - statistics.median(sample_left))
    differences.sort()
    return differences[int(rounds * 0.025)], differences[int(rounds * 0.975)]


def main():
    runs = {}
    for line in open(sys.argv[1]):
        match = LINE.match(line)
        if not match:
            continue
        workload, label = match.group(1), match.group(2)
        compile_ms, read_ms, write_ms = float(match.group(3)), float(match.group(5)), float(match.group(7))
        runs.setdefault(workload, {}).setdefault(label, []).append((compile_ms + read_ms + write_ms, compile_ms, read_ms, write_ms, int(match.group(6)), int(match.group(8))))
    failed = 0
    for workload, sides in runs.items():
        total = {label: [run[0] for run in values] for label, values in sides.items()}
        base = statistics.median(total['nocache-a'])
        low, high = median_difference_interval(total['nocache-a'], total['nocache-b'])
        floor = max(abs(low), abs(high)) / base * 100
        aa = (statistics.median(total['nocache-b']) - base) / base * 100
        first = (statistics.median(total['visit1']) - base) / base * 100
        first_b = (statistics.median(total['visit1']) - statistics.median(total['nocache-b'])) / statistics.median(total['nocache-b']) * 100
        verdict = 'PASS' if first <= floor else 'FAIL'
        failed += verdict == 'FAIL'
        print(f'== {workload}: JS-thread script ms (compile + cache read + cache write), medians, n per side {", ".join(f"{k} {len(v)}" for k, v in sorted(total.items()))}')
        for label in ('nocache-a', 'nocache-b', 'visit1', 'visit2'):
            values = sides.get(label, [])
            if not values:
                continue
            print(f'  {label:9} total {statistics.median([v[0] for v in values]):8.1f}  compile {statistics.median([v[1] for v in values]):8.1f}  '
                  f'read {statistics.median([v[2] for v in values]):6.1f} ({values[0][4]} hits)  write {statistics.median([v[3] for v in values]):6.1f} ({values[0][5]} writes)'
                  f'  raw {" ".join(f"{v[0]:.1f}" for v in values)}')
        print(f'  A/A (nocache-b vs a) {aa:+.1f} %; noise floor (95 % bootstrap of the A/A median difference) +-{floor:.1f} %')
        print(f'  first visit vs nocache-a {first:+.1f} % (vs nocache-b {first_b:+.1f} %): {verdict}')
        if 'visit2' in total:
            print(f'  second visit: nocache-a / visit2 = {base / statistics.median(total["visit2"]):.1f}x less JS-thread script time')
    # ScriptCacheBench's end-to-end numbers per fixture (PageScripts.run wall time: compile or
    # read, run, load events), for reading next to the JS-thread totals; not part of the verdict.
    detail = {}
    for line in open(sys.argv[1]):
        match = re.match(r'^RUN-DETAIL sites (\S+) RESULT (\S+) scripts ([\d.]+) ms load ([\d.]+) ms', line)
        if match:
            detail.setdefault(match.group(2), {}).setdefault(match.group(1), []).append(float(match.group(3)))
    if detail:
        print('== sites end to end, PageScripts.run ms medians: nocache-a / nocache-b / visit1 / visit2')
        for fixture, sides in detail.items():
            print(f'  {fixture:17} ' + ' / '.join(f'{statistics.median(sides[label]):.1f}' for label in ('nocache-a', 'nocache-b', 'visit1', 'visit2') if label in sides))
    print(f'workloads failed {failed} of {len(runs)}')
    sys.exit(1 if failed else 0)


main()
