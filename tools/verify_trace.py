#!/usr/bin/env python3
"""Verify the decoded program against recorded instruction traces."""
import argparse
import struct
import sys
from collections import Counter

import opcodes65816 as ops
import disasm65816 as dis

TRACE_HDR = struct.Struct("<8sII")
TRACE_REC = struct.Struct("<IIHHHHHBBBBQ")


def parse_trace(path):
    data = open(path, "rb").read()
    magic, ver, recsize = TRACE_HDR.unpack_from(data, 0)
    if magic != b"SRTRACE1" or recsize != TRACE_REC.size:
        raise SystemExit(f"bad trace file {path}: magic={magic} recsize={recsize}")
    return [TRACE_REC.unpack_from(data, o) for o in range(TRACE_HDR.size, len(data) - recsize + 1, recsize)]


def addr24_to_off(addr, rom_size):
    bank = (addr >> 16) & 0xFF
    a = addr & 0xFFFF
    b = bank & 0x7F
    if a >= 0x8000 or b >= 0x40:
        return ((b << 15) | (a & 0x7FFF)) & (rom_size - 1)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", required=True)
    ap.add_argument("--cov-ext", required=True)
    ap.add_argument("--trace", action="append", required=True)
    ap.add_argument("--max-report", type=int, default=12)
    args = ap.parse_args()

    rom = open(args.rom, "rb").read()
    cov = dis.load_coverage(args.cov_ext)
    decoded, claimed, conflicts, tf, pc = dis.decode_program(rom, cov)
    stats = Counter()
    samples = []

    def sample(kind, info):
        if len(samples) < args.max_report * 4:
            samples.append((kind, info))

    for path in args.trace:
        recs = parse_trace(path)
        stats["trace_files"] += 1
        stats["records"] += len(recs)
        for i, r in enumerate(recs):
            frame, addr, a, x, y, sp, dp, db, flags, opcode, misc, cycles = r
            if misc & 2:
                stats["interrupt_dispatches_skipped"] += 1
                continue
            off = addr24_to_off(addr, len(rom))
            if off is None:
                stats["non_rom_records"] += 1
                continue
            d = decoded.get(off)
            if d is None:
                stats["not_decoded"] += 1
                sample("not_decoded", f"{path} f{frame} {addr:06X} op={opcode:02X}")
                continue
            stats["decoded_checked"] += 1
            if d["opcode"] != opcode:
                stats["opcode_mismatch"] += 1
                sample("opcode_mismatch", f"{path} f{frame} {addr:06X} trace={opcode:02X} dis={d['opcode']:02X}")
                continue
            mnem, mode = ops.OPCODES[opcode]
            if mode in ("immM", "immX") and (flags & 0xC0) != (d["flags"] & 0xC0):
                stats["imm_flag_mismatch"] += 1
                sample("imm_flag_mismatch", f"{path} f{frame} {addr:06X} {mnem} trace_mx={flags & 0xC0:02X} dis_mx={d['flags'] & 0xC0:02X}")
            if i + 1 >= len(recs):
                continue
            nxt = recs[i + 1]
            nframe, naddr, nmisc = nxt[0], nxt[1], nxt[10]
            if nframe != frame or (nmisc & 2):
                continue
            stats["next_checked"] += 1
            exp_fall = (addr & 0xFF0000) | ((addr + d["length"]) & 0xFFFF)
            if mode in ("rel8", "rel16"):
                exp_tgt = (addr & 0xFF0000) | (d["target"] & 0xFFFF) if d["target"] is not None else None
                if naddr not in (exp_fall, exp_tgt):
                    stats["branch_next_mismatch"] += 1
                    sample("branch_next_mismatch", f"{path} f{frame} {addr:06X} {mnem} next={naddr:06X} fall={exp_fall:06X} tgt={exp_tgt}")
                continue
            if mnem in ("jsr", "jsl", "jmp", "jml"):
                if d["target"] is None:
                    # Indirect call/jump: target is data-dependent; cannot statically verify.
                    stats["indirect_targets_skipped"] += 1
                    continue
                tgt_ok = False
                if mode == "abs":
                    exp_tgt = (addr & 0xFF0000) | (d["target"] & 0xFFFF)
                else:
                    exp_tgt = d["target"]
                tgt_ok = ((naddr ^ exp_tgt) & 0x7FFFFF) == 0
                if mnem in ("jsr", "jsl"):
                    if naddr != exp_fall and not tgt_ok:
                        stats["call_next_mismatch"] += 1
                        sample("call_next_mismatch", f"{path} f{frame} {addr:06X} {mnem} next={naddr:06X} fall={exp_fall:06X} tgt={d['target']}")
                elif d["target"] is not None and not tgt_ok:
                    stats["jump_next_mismatch"] += 1
                    sample("jump_next_mismatch", f"{path} f{frame} {addr:06X} {mnem} next={naddr:06X} tgt={d['target']}")
                continue
            if mnem in ("rts", "rtl", "rti", "stp", "wai", "brk", "cop", "wdm"):
                continue
            if mnem in ("mvn", "mvp"):
                # Block moves re-execute the same instruction until count reaches zero.
                if naddr != exp_fall and naddr != addr:
                    stats["blockmove_next_mismatch"] += 1
                    sample("blockmove_next_mismatch", f"{path} f{frame} {addr:06X} {mnem} next={naddr:06X} expected={exp_fall:06X}")
                continue
            if naddr != exp_fall:
                stats["sequential_next_mismatch"] += 1
                sample("sequential_next_mismatch", f"{path} f{frame} {addr:06X} {mnem} len={d['length']} next={naddr:06X} expected={exp_fall:06X}")

    print("== trace verification ==")
    for k in sorted(stats):
        print(f"  {k}: {stats[k]}")
    bad = sum(stats[k] for k in ("not_decoded", "opcode_mismatch", "imm_flag_mismatch",
                                 "branch_next_mismatch", "call_next_mismatch",
                                 "jump_next_mismatch", "sequential_next_mismatch"))
    print("TOTAL PROBLEMS:", bad)
    for kind, info in samples:
        print(f"  [{kind}] {info}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
