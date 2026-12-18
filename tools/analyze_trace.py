#!/usr/bin/env python3
"""Phase 0 trace / write-log analysis for Shadowrun SNES (LakeSnes harness)."""
import argparse
import collections
import struct

TRACE_HDR = struct.Struct("<8sII")
TRACE_REC = struct.Struct("<IIHHHHHBBBBQ")
WRITE_REC = struct.Struct("<IIB3xQ")

CTRL = {
    0x20: ("JSR abs", "call", 3), 0x22: ("JSL long", "call", 4),
    0x4C: ("JMP abs", "jmp", 3), 0x5C: ("JML long", "jmp", 4),
    0x6C: ("JMP (abs)", "indirect", 3), 0x7C: ("JMP (abs,x)", "indirect", 3),
    0x60: ("RTS", "ret", 1), 0x6B: ("RTL", "ret", 1), 0x40: ("RTI", "ret", 1),
    0x80: ("BRA rel8", "branch", 2), 0x10: ("BPL rel8", "branch", 2),
    0x30: ("BMI rel8", "branch", 2), 0x50: ("BVC rel8", "branch", 2),
    0x70: ("BVS rel8", "branch", 2), 0x90: ("BCC rel8", "branch", 2),
    0xB0: ("BCS rel8", "branch", 2), 0xD0: ("BNE rel8", "branch", 2),
    0xF0: ("BEQ rel8", "branch", 2), 0x82: ("BRL rel16", "branch", 3),
}


def rom_offset(addr, rom_size):
    bank = ((addr >> 16) & 0xFF) & 0x7F
    a = addr & 0xFFFF
    if a >= 0x8000 or bank >= 0x40:
        return ((bank << 15) | (a & 0x7FFF)) & (rom_size - 1)
    return None


def classify_write(addr):
    bank = (addr >> 16) & 0xFF
    a = addr & 0xFFFF
    if a < 0x2000 and (bank < 0x40 or 0x80 <= bank < 0xC0):
        return "WRAM mirror"
    if bank in (0x7E, 0x7F):
        return "WRAM"
    if ((0x70 <= bank < 0x7E) or bank >= 0xF0) and a < 0x8000:
        return "SRAM"
    if bank < 0x40 or 0x80 <= bank < 0xC0:
        if 0x2100 <= a < 0x2200:
            return "APU port" if 0x2140 <= a <= 0x2143 else "B-bus ($21xx)"
        if 0x4200 <= a < 0x4400:
            return "CPU/IO ($42xx)" if a in (0x4200, 0x4201, 0x4202, 0x4203, 0x4210, 0x4211, 0x4212) else "DMA/HDMA ($43xx)"
        if a in (0x4016, 0x4017):
            return "JOY ($4016/7)"
    return "other"


def parse_trace(path):
    data = open(path, "rb").read()
    magic, ver, recsize = TRACE_HDR.unpack_from(data, 0)
    assert magic == b"SRTRACE1" and recsize == TRACE_REC.size, (magic, recsize)
    return [TRACE_REC.unpack_from(data, o) for o in range(TRACE_HDR.size, len(data) - recsize + 1, recsize)]


def parse_writes(path):
    data = open(path, "rb").read()
    magic, ver, recsize = TRACE_HDR.unpack_from(data, 0)
    assert magic == b"SRWRITE1" and recsize == WRITE_REC.size, (magic, recsize)
    return [WRITE_REC.unpack_from(data, o) for o in range(TRACE_HDR.size, len(data) - recsize + 1, recsize)]


def decode_ctrl(rec, rom):
    frame, addr, a, x, y, sp, dp, db, flags, opcode, misc, cycles = rec
    if misc & 2:
        return None
    name, kind, length = CTRL.get(opcode, ("", "", 0))
    if not kind:
        return None
    ro = rom_offset(addr, len(rom))
    if ro is None:
        return None
    b = rom[ro:ro + length]
    if len(b) < length:
        return None
    if kind in ("call", "jmp") and length == 3:
        target = (addr & 0xFF0000) | (b[1] | (b[2] << 8))
    elif kind in ("call", "jmp") and length == 4:
        target = b[1] | (b[2] << 8) | (b[3] << 16)
    elif kind == "branch" and length == 2:
        rel = b[1] - 256 if b[1] & 0x80 else b[1]
        target = (addr & 0xFF0000) | ((addr + 2 + rel) & 0xFFFF)
    elif kind == "branch" and length == 3:
        rel = b[1] | (b[2] << 8)
        if rel & 0x8000:
            rel -= 0x10000
        target = (addr & 0xFF0000) | ((addr + 3 + rel) & 0xFFFF)
    else:
        target = None
    return name, kind, target
def report_trace(recs, rom, limit):
    print(f"trace records: {len(recs)}")
    frames = sorted(set(r[0] for r in recs))
    print(f"frames covered: {frames[0]}..{frames[-1]} ({len(frames)})")

    banks = collections.defaultdict(set)
    for r in recs:
        banks[(r[1] >> 16) & 0xFF].add(r[1])
    print("\nCPU banks executed (entries = unique instruction-start addresses):")
    for b in sorted(banks):
        addrs = banks[b]
        print(f"  ${b:02X}: {len(addrs)} entries, min ${min(addrs) & 0xFFFF:04X}, max ${max(addrs) & 0xFFFF:04X}")

    print(f"\nfirst {limit} instructions:")
    for r in recs[:limit]:
        frame, addr, a, x, y, sp, dp, db, flags, opcode, misc, cycles = r
        tag = "INT" if (misc & 2) else f"{opcode:02X}"
        print(f"  f{frame:<4} cyc={cycles:<8} {addr >> 16:02X}:{addr & 0xFFFF:04X}  op={tag:<3} "
              f"A={a:04X} X={x:04X} Y={y:04X} SP={sp:04X} DP={dp:04X} DB={db:02X} flags={flags:02X}")

    first_seen = {}
    for r in recs:
        b = (r[1] >> 16) & 0xFF
        if b not in first_seen:
            first_seen[b] = r
    print("\nfirst entry into each CPU bank:")
    for b in sorted(first_seen):
        r = first_seen[b]
        print(f"  bank ${b:02X} at f{r[0]} {r[1] >> 16:02X}:{r[1] & 0xFFFF:04X}")

    counter = collections.Counter(r[1] for r in recs)
    print("\ntop 15 hottest instruction-start addresses:")
    for addr, cnt in counter.most_common(15):
        print(f"  {addr >> 16:02X}:{addr & 0xFFFF:04X}  x{cnt}")

    calls, jmps, branches, indirects = (collections.Counter() for _ in range(4))
    for r in recs:
        d = decode_ctrl(r, rom)
        if d is None:
            continue
        name, kind, target = d
        if kind == "call" and target is not None:
            calls[target] += 1
        elif kind == "jmp" and target is not None:
            jmps[target] += 1
        elif kind == "branch" and target is not None:
            branches[target] += 1
        elif kind == "indirect":
            indirects[(r[1], name)] += 1
    print(f"\nunique call targets (JSR/JSL): {len(calls)}")
    for target, cnt in calls.most_common(25):
        print(f"  {target >> 16:02X}:{target & 0xFFFF:04X}  x{cnt}")
    print(f"\nunique jump targets (JMP/JML): {len(jmps)}")
    for target, cnt in jmps.most_common(25):
        print(f"  {target >> 16:02X}:{target & 0xFFFF:04X}  x{cnt}")
    print(f"\nindirect jumps executed: {len(indirects)}")
    for (addr, name), cnt in list(indirects.items())[:10]:
        print(f"  {addr >> 16:02X}:{addr & 0xFFFF:04X} {name} x{cnt}")

def report_writes(wrecs):
    print(f"\nwrite records: {len(wrecs)}")
    regions = collections.Counter()
    haddr = collections.Counter()
    wram_addrs = collections.Counter()
    sram_addrs = collections.Counter()
    apu_writes = []
    for frame, addr, val, cycles in wrecs:
        reg = classify_write(addr)
        regions[reg] += 1
        if reg in ("B-bus ($21xx)", "APU port", "DMA/HDMA ($43xx)", "CPU/IO ($42xx)", "JOY ($4016/7)"):
            haddr[addr & 0xFFFF] += 1
        if reg == "WRAM":
            wram_addrs[addr & 0x1FFFF] += 1
        if reg == "SRAM":
            sram_addrs[addr] += 1
        if reg == "APU port":
            apu_writes.append((frame, addr, val, cycles))
    print("writes by region:")
    for reg, cnt in regions.most_common():
        print(f"  {reg}: {cnt}")
    print("\nhardware register writes (distinct addresses, all banks):")
    for a, cnt in sorted(haddr.items()):
        print(f"  ${a:04X}: x{cnt}")
    print("\nAPU port write summary:")
    print(f"  total {len(apu_writes)} writes to $2140-$2143")
    if apu_writes:
        print(f"  first frame {apu_writes[0][0]}, last frame {apu_writes[-1][0]}")
        print("  first 48 writes (frame:addr=val):")
        line = [f"{f}:{a & 0xFFFF:04X}={v:02X}" for f, a, v, c in apu_writes[:48]]
        print("   ", " ".join(line))
        byport = collections.Counter(a & 0xFFFF for _, a, _, _ in apu_writes)
        print("  by port:", {f"${k:04X}": v for k, v in sorted(byport.items())})
    print(f"\nWRAM distinct addresses written: {len(wram_addrs)}")
    print("  top 20:", [f"${a:05X}x{c}" for a, c in wram_addrs.most_common(20)])
    print(f"SRAM distinct addresses written: {len(sram_addrs)}")
    print("  top 10:", [f"${a:06X}x{c}" for a, c in sram_addrs.most_common(10)])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", required=True)
    ap.add_argument("--trace", required=True)
    ap.add_argument("--writes")
    ap.add_argument("--limit", type=int, default=32)
    args = ap.parse_args()
    rom = open(args.rom, "rb").read()
    report_trace(parse_trace(args.trace), rom, args.limit)
    if args.writes:
        report_writes(parse_writes(args.writes))


if __name__ == "__main__":
    main()

