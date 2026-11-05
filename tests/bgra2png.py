#!/usr/bin/env python3
"""BGRA dump (u32 "BGRA" magic, width, height, f32 scale, then premultiplied
0xAARRGGBB pixels; tests/raster_fixtures.c, tests/site_probe.c --raster) to a PNG.
Pages paint their own background, so alpha is dropped over white.
  tests/bgra2png.py in.bgra out.png
"""
import struct
import sys
import zlib

data = open(sys.argv[1], "rb").read()
magic, width, height, _scale = struct.unpack_from("<IIIf", data, 0)
assert magic == 0x41524742, "not a BGRA dump"
pixels = struct.unpack_from("<%dI" % (width * height), data, 16)
rows = []
for y in range(height):
    row = bytearray([0])
    for value in pixels[y * width:(y + 1) * width]:
        alpha = value >> 24
        # Premultiplied over white: channel + (255 - alpha).
        red = min(255, ((value >> 16) & 255) + 255 - alpha)
        green = min(255, ((value >> 8) & 255) + 255 - alpha)
        blue = min(255, (value & 255) + 255 - alpha)
        row += bytes((red, green, blue))
    rows.append(bytes(row))


def chunk(kind, body):
    return struct.pack(">I", len(body)) + kind + body + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF)


png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
png += chunk(b"IDAT", zlib.compress(b"".join(rows), 6)) + chunk(b"IEND", b"")
open(sys.argv[2], "wb").write(png)
