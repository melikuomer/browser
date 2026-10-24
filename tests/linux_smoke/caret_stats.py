#!/usr/bin/env python3
"""Carets in a text field, read from a PNG written by tests/linux_grab.c, for the Linux smoke
test (#102). A caret is a vertical bar: a column whose dark pixels run unbroken for at least
MIN_RUN rows. Glyphs never do at the sizes the test uses (an ascender is about 0.75 em), so
counting such column runs counts carets, and the skin drawing one of its own beside the core's
shows up as two.
  caret_stats.py PNG X Y WIDTH HEIGHT MIN_RUN
    -> "carets N at x0-x1/y0-y1 ... ink_right X"
The region is the field's inside (its border left out: an unfocused border is grey enough to read
as a bar). Dark: max(R,G,B) < 160, so a 1 px bar straddling two columns at half coverage still
counts. ink_right: the rightmost dark column that is not part of a caret (the text's end), -1 when
there is none."""
import struct
import sys
import zlib

path = sys.argv[1]
x0, y0, width, height, minimum_run = map(int, sys.argv[2:7])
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


def dark(x, y):
    offset = y * stride + 1 + x * 3
    return max(raw[offset], raw[offset + 1], raw[offset + 2]) < 160


columns = []  # (x, longest run, its top, any dark pixel)
for x in range(max(0, x0), min(image_width, x0 + width)):
    longest = 0
    longest_top = -1
    run = 0
    any_dark = False
    for y in range(max(0, y0), min(image_height, y0 + height)):
        if dark(x, y):
            any_dark = True
            run += 1
            if run > longest:
                longest = run
                longest_top = y - run + 1
        else:
            run = 0
    columns.append((x, longest, longest_top, any_dark))

carets = []
ink_right = -1
for x, longest, top, any_dark in columns:
    if longest >= minimum_run:
        if carets and carets[-1][1] == x - 1:
            first, _, caret_top, caret_bottom = carets[-1]
            carets[-1] = (first, x, min(caret_top, top), max(caret_bottom, top + longest - 1))
        else:
            carets.append((x, x, top, top + longest - 1))
    elif any_dark:
        ink_right = x
print('carets %d at %s ink_right %d' % (len(carets), ' '.join('%d-%d/%d-%d' % caret for caret in carets) or '-', ink_right))
