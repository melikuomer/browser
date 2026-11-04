import sys
sys.path.insert(0, sys.argv[0].rsplit('/', 1)[0])
from opnames import names
table = names(sys.argv[2])
ops = {}
pairs = []
for line in open(sys.argv[1]):
    f = line.split()
    if f[0] == 'op':
        ops[int(f[1])] = int(f[2])
    elif f[0] == 'pair':
        pairs.append((int(f[3]), int(f[1]), int(f[2])))
    else:
        print(line.strip())
total = sum(ops.values())
print('dispatched opcodes', total)
n = lambda i: table[i][0] if i < len(table) else '#%d' % i
for i, c in sorted(ops.items(), key=lambda x: -x[1])[:45]:
    print('%6.2f %%  %12d  %s' % (100.0 * c / total, c, n(i)))
print('-- pairs')
for c, a, b in sorted(pairs, reverse=True)[:40]:
    print('%6.2f %%  %12d  %s -> %s' % (100.0 * c / total, c, n(a), n(b)))
