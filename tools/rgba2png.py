#!/usr/bin/env python3
"""Convert lrrun RGBA8888 dumps (fb.rgba + fb.txt) to PNG using stdlib only."""
import struct
import sys
import zlib


def chunk(tag, data):
    c = struct.pack(">I", len(data)) + tag + data
    return c + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def convert(rgba_path, meta_path, png_path):
    w, h = map(int, open(meta_path).read().split())
    d = open(rgba_path, "rb").read()
    if len(d) != w * h * 4:
        raise SystemExit(f"{rgba_path}: {len(d)} bytes, expected {w*h*4}")
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        for x in range(w):
            off = (y * w + x) * 4
            raw += d[off:off + 3]
    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    open(png_path, "wb").write(png)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        raise SystemExit("usage: rgba2png.py fb.rgba fb.txt out.png")
    convert(sys.argv[1], sys.argv[2], sys.argv[3])
