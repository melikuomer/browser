#!/usr/bin/env python3
"""Where a line of text's ink sits against the red box laid out right after it, for the Linux
smoke test's text_widths case (#94), in a PNG from tests/linux_grab.c (8-bit RGB, filter 0).
  text_runs.py PNG X Y WIDTH HEIGHT  ->  "segments N ink_right R red_left L"
segments: runs of columns holding text ink (any pixel with max(R,G,B) < 100), separated by
columns with none: ten letters drawn at their own advances are ten runs, letters drawn closer
than their width merge. ink_right: the last ink column; red_left: the first column of the red
box (R>200, G<60, B<60), -1 when absent. Glyphs drawn wider than layout measured them reach
into the box: ink_right >= red_left."""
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
ink = [False] * image_width
red_left = -1
for y in range(max(0, y0), min(image_height, y0 + height)):
    row = raw[y * stride:(y + 1) * stride]
    assert row[0] == 0, 'filtered rows are not read here'
    for x in range(max(0, x0), min(image_width, x0 + width)):
        r, g, b = row[1 + x * 3:4 + x * 3]
        if max(r, g, b) < 100:
            ink[x] = True
        if r > 200 and g < 60 and b < 60 and (red_left < 0 or x < red_left):
            red_left = x
segments = 0
ink_right = -1
for x in range(image_width):
    if ink[x]:
        ink_right = x
        if x == 0 or not ink[x - 1]:
            segments += 1
print('segments %d ink_right %d red_left %d' % (segments, ink_right, red_left))
