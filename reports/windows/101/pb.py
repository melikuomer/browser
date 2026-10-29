import sys
def varint(b, i):
    v = 0; s = 0
    while True:
        c = b[i]; i += 1; v |= (c & 0x7f) << s; s += 7
        if c < 0x80: return v, i
def fields(b):
    i = 0; out = []
    while i < len(b):
        key, i = varint(b, i); f, w = key >> 3, key & 7
        if w == 0: v, i = varint(b, i); out.append((f, 'v', v))
        elif w == 2: n, i = varint(b, i); out.append((f, 'b', b[i:i+n])); i += n
        elif w == 1: out.append((f, '64', b[i:i+8])); i += 8
        elif w == 5: out.append((f, '32', b[i:i+4])); i += 4
        else: raise ValueError('wire %d' % w)
    return out
def dump(b, depth=0, maxdepth=3):
    try: fs = fields(b)
    except Exception: return False
    for f, t, v in fs:
        if t == 'b':
            print('  ' * depth + '%d: bytes[%d] %s' % (f, len(v), v[:24].hex()))
            if depth < maxdepth and len(v) > 0: dump(v, depth + 1, maxdepth)
        else:
            print('  ' * depth + '%d: %s %s' % (f, t, v if t == 'v' else v.hex()))
    return True
line = open(sys.argv[1]).read().strip()
hexs = line.split('hex=')[1]
b = bytes.fromhex(hexs)
print('total', len(b))
dump(b, 0, int(sys.argv[2]) if len(sys.argv) > 2 else 1)
