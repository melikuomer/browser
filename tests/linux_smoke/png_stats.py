#!/usr/bin/env python3
"""Pixel counts in a region of a PNG written by tests/linux_grab.c (8-bit RGB, filter 0 rows),
for the Linux smoke test (#90): no imaging library on this VM.
  png_stats.py PNG X Y WIDTH HEIGHT  ->  "pixels N red N blue N dark N white N black N"
red: R>200, G<60, B<60; blue: B>200, R<60, G<60; green: G>200, R<60, B<60;
pink: R>230, 100<G<160, 100<B<160 (red at half alpha over white); dark: max(R,G,B) < 100 (text);
white: all > 245; black: all < 16."""
import struct
import sys
import zlib

path, x0, y0, width, height = sys.argv[1], *map(int, sys.argv[2:6])
data = open(path, 'rb').read()
assert data[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
at = 8
idat = b''
image_width = image_height = 0
while at < len(data):
    length, kind = struct.unpack('>I4s', data[at:at + 8])
    body = data[at + 8:at + 8 + length]
    if kind == b'IHDR':
        image_width, image_height, depth, color = struct.unpack('>IIBB', body[:10])
        assert depth == 8 and color == 2, 'only 8-bit RGB'
    elif kind == b'IDAT':
        idat += body
    at += 12 + length
raw = zlib.decompress(idat)
stride = image_width * 3 + 1
counts = dict(pixels=0, red=0, blue=0, dark=0, white=0, black=0, green=0, pink=0)
for y in range(max(0, y0), min(image_height, y0 + height)):
    row = raw[y * stride:(y + 1) * stride]
    assert row[0] == 0, 'filtered rows are not read here'
    for x in range(max(0, x0), min(image_width, x0 + width)):
        r, g, b = row[1 + x * 3:4 + x * 3]
        counts['pixels'] += 1
        counts['red'] += r > 200 and g < 60 and b < 60
        counts['blue'] += b > 200 and r < 60 and g < 60
        counts['dark'] += max(r, g, b) < 100
        counts['white'] += min(r, g, b) > 245
        counts['black'] += max(r, g, b) < 16
        counts['green'] += g > 200 and r < 60 and b < 60
        counts['pink'] += r > 230 and 100 < g < 160 and 100 < b < 160
print(' '.join('%s %d' % item for item in counts.items()))
