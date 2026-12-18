#!/usr/bin/env python3
"""Compare LakeSnes-harness and libretro-bsnes runs of the same scenario."""
import argparse
import csv
import math
import os
import struct


def read_csv(path):
    rows = {}
    for r in csv.DictReader(open(path)):
        rows[int(r["frame"])] = r
    return rows


def read_blob(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


def diff_ranges(diffs, gap=8):
    runs = []
    for i in diffs:
        if runs and i - runs[-1][1] <= gap:
            runs[-1][1] = i
        else:
            runs.append([i, i])
    return runs


def compare_dumps(ref_dir, lr_dir, frames):
    print("\n== dump comparison ==")
    for f in frames:
        rd = os.path.join(ref_dir, f"frame_{f:05d}")
        ld = os.path.join(lr_dir, f"frame_{f:05d}")
        wa = read_blob(os.path.join(rd, "wram.bin"))
        wb = read_blob(os.path.join(ld, "wram.bin"))
        if wa is None or wb is None:
            print(f"frame {f}: missing WRAM dump")
            continue
        sa = read_blob(os.path.join(rd, "sram.bin"))
        sb = read_blob(os.path.join(ld, "sram.bin"))
        ds = [i for i in range(min(len(sa or b""), len(sb or b""))) if (sa or b"")[i] != (sb or b"")[i]]
        dw = [i for i in range(min(len(wa), len(wb))) if wa[i] != wb[i]]
        runs = diff_ranges(dw)
        # ignore direct-page/stack scratch bytes when judging semantic state
        ignore = set(range(0x100, 0x200)) | set(range(0x1C00, 0x2000))
        d_ign = [i for i in dw if i not in ignore]
        print(f"frame {f}: wram diff {len(dw)} bytes ({len(d_ign)} outside 0x100-0x1FF/0x1C00-0x1FFF), "
              f"sram diff {len(ds)} bytes")
        if runs:
            print("   ranges:", [(hex(a), hex(b), b - a + 1) for a, b in runs[:12]])
        aa = read_blob(os.path.join(rd, "audio.bin"))
        ab = read_blob(os.path.join(ld, "audio.s16"))
        if aa and ab:
            n = min(len(aa), len(ab)) // 2
            va = struct.unpack_from("<%dh" % n, aa, 0)
            vb = struct.unpack_from("<%dh" % n, ab, 0)
            rmsa = math.sqrt(sum(x * x for x in va) / max(1, n))
            rmsb = math.sqrt(sum(x * x for x in vb) / max(1, n))
            dot = sum(va[i] * vb[i] for i in range(n))
            na = math.sqrt(sum(x * x for x in va)) or 1.0
            nb = math.sqrt(sum(x * x for x in vb)) or 1.0
            corr = dot / (na * nb)
            print(f"   audio: samples {len(aa)//2} vs {len(ab)//2}, rms {rmsa:.1f} vs {rmsb:.1f}, corr {corr:.3f}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ref-csv", required=True)
    ap.add_argument("--lr-csv", required=True)
    ap.add_argument("--ref-dumps")
    ap.add_argument("--lr-dumps")
    args = ap.parse_args()

    ref = read_csv(args.ref_csv)
    lr = read_csv(args.lr_csv)
    common = sorted(set(ref) & set(lr))
    sr_ok = sum(1 for f in common if ref[f]["sram"] == lr[f]["sram"])
    wram_ok = sum(1 for f in common if ref[f]["wram"] == lr[f]["wram"])
    print("== per-frame hash comparison ==")
    print(f"common frames: {len(common)} (ref {len(ref)}, lr {len(lr)})")
    print(f"SRAM hashes identical: {sr_ok}/{len(common)}")
    print(f"WRAM hashes identical: {wram_ok}/{len(common)}")
    sram_bad = [f for f in common if ref[f]["sram"] != lr[f]["sram"]]
    wram_bad = [f for f in common if ref[f]["wram"] != lr[f]["wram"]]
    if sram_bad:
        print("first SRAM mismatches:", sram_bad[:10])
    if wram_bad:
        print("first WRAM mismatches:", wram_bad[:10])

    if args.ref_dumps and args.lr_dumps:
        frames = []
        for name in sorted(os.listdir(args.ref_dumps)):
            if name.startswith("frame_"):
                f = int(name.split("_")[1])
                if os.path.isdir(os.path.join(args.lr_dumps, name)):
                    frames.append(f)
        compare_dumps(args.ref_dumps, args.lr_dumps, frames)


if __name__ == "__main__":
    main()
