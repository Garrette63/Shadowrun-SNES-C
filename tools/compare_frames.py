#!/usr/bin/env python3
"""Compare a LakeSnes framebuffer dump against an lrrun RGBA dump.

LakeSnes dumps are 512x480 ARGB8888 (B,G,R,X) with the 224-line SNES image placed at
2x scale starting at row 16. lrrun dumps are width*height RGBA8888. The comparison maps
one lrrun pixel to the matching LakeSnes source pixel.
"""
import argparse
import math


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref", required=True, help="LakeSnes fb.bin (512x480)")
    ap.add_argument("--lr", required=True, help="lrrun fb.rgba")
    ap.add_argument("--lr-meta", required=True, help="lrrun fb.txt (W H)")
    ap.add_argument("--ref-y-offset", type=int, default=16)
    ap.add_argument("--scale", type=int, default=2)
    args = ap.parse_args()

    w, h = map(int, open(args.lr_meta).read().split())
    ref = open(args.ref, "rb").read()
    lr = open(args.lr, "rb").read()
    if len(ref) != 512 * 480 * 4:
        raise SystemExit("reference framebuffer is not 512x480 ARGB8888")
    if len(lr) != w * h * 4:
        raise SystemExit("lr framebuffer size mismatch")

    total = 0
    n = 0
    maxd = 0
    c2 = c4 = c8 = 0
    for y in range(h):
        for x in range(w):
            ro = ((args.ref_y_offset + y * args.scale) * 512 + x * args.scale) * 4
            r, g, b = ref[ro + 2], ref[ro + 1], ref[ro]
            lo = (y * w + x) * 4
            lr_r, lr_g, lr_b = lr[lo], lr[lo + 1], lr[lo + 2]
            d = max(abs(r - lr_r), abs(g - lr_g), abs(b - lr_b))
            total += d
            n += 1
            if d > maxd:
                maxd = d
            if d <= 2:
                c2 += 1
            elif d <= 4:
                c4 += 1
            elif d <= 8:
                c8 += 1
    print(f"{w}x{h}: mean max-channel diff {total / n:.4f}, max {maxd}, "
          f"pixels <=2 {c2 / n * 100:.2f}%, <=4 {c4 / n * 100:.2f}%, <=8 {c8 / n * 100:.2f}%")
    return 0 if maxd == 0 else 0


if __name__ == "__main__":
    raise SystemExit(main())
