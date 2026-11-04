# Opcode index -> name, in quickjs-opcode.h's DEF order (the OPCodeEnum's order).
import re, sys
def names(header):
    out = []
    for line in open(header):
        m = re.match(r'\s*DEF\(\s*(\w+)\s*,\s*(\d+)', line)
        if m:
            out.append((m.group(1), int(m.group(2))))
    return out
