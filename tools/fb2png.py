#!/usr/bin/env python3
"""Convert a LakeSnes 512x480 ARGB8888 (little-endian u32, 0x00RRGGBB) framebuffer
dump (fb.bin) to a PNG using only the Python standard library."""
import struct
import sys
import zlib

WIDTH = 512
HEIGHT = 480


def write_png(path, width, height, rgb_rows):
    def chunk(tag, data):
        c = struct.pack(">I", len(data)) + tag + data
        c += struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        return c

    raw = bytearray()
    for row in rgb_rows:
        raw.append(0)  # filter type 0
        raw.extend(row)
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def convert(fb_path, png_path):
    with open(fb_path, "rb") as f:
        data = f.read()
    expected = WIDTH * HEIGHT * 4
    if len(data) != expected:
        raise SystemExit(f"{fb_path}: got {len(data)} bytes, expected {expected}")
    rows = []
    for y in range(HEIGHT):
        base = y * WIDTH * 4
        row = bytearray(WIDTH * 3)
        for x in range(WIDTH):
            v = struct.unpack_from("<I", data, base + x * 4)[0]
            row[x * 3 + 0] = (v >> 16) & 0xFF  # R
            row[x * 3 + 1] = (v >> 8) & 0xFF   # G
            row[x * 3 + 2] = v & 0xFF          # B
        rows.append(row)
    write_png(png_path, WIDTH, HEIGHT, rows)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: fb2png.py fb.bin out.png")
    convert(sys.argv[1], sys.argv[2])
