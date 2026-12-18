#!/usr/bin/env python3
"""Disassemble trace-covered 65816 code and emit round-trip-able assembly.

Inputs: ROM + coverage_ext.bin from refrun (per-instruction-start flags, hits, opcode).
Output: per-32KiB-bank .asm files, symbols.txt, and a JSON summary report.

Bytes covered by executed instructions are decoded into real instructions using the
M/X flag values recorded at first execution; remaining bytes are emitted as .byte data.
Decoding is intentionally limited to trace-covered instructions in this phase.
"""
import argparse
import json
import os
import struct
from collections import deque

import opcodes65816 as ops

COV_REC = struct.Struct("<IIBBBBBBH")  # firstFrame,hits,flagsOr,flagsAnd,miscOr,miscAnd,opcode,bankFirst,pad
assert COV_REC.size == 16

VECTORS = {
    0x00FFFC: ("reset", "reset vector"),
    0x00FFEA: ("irq_native", "IRQ native vector"),
    0x00FFE6: ("nmi_native", "NMI native vector"),
    0x00FFFA: ("nmi_emu", "NMI emulation vector"),
    0x00FFFE: ("irqbrk_emu", "IRQ/BRK emulation vector"),
    0x00FFE4: ("abort_native", "ABORT native vector"),
    0x00FFE0: ("cop_native", "COP native vector"),
    0x00FFE2: ("brk_native", "BRK native vector"),
    0x00FFEE: ("unused_ffEE", "unused vector"),
    0x00FFF0: ("unused_ffF0", "unused vector"),
    0x00FFF2: ("unused_ffF2", "unused vector"),
    0x00FFEC: ("unused_ffEC", "unused vector"),
    0x00FFE8: ("unused_ffE8", "unused vector"),
    0x00FFF4: ("cop_emu", "COP emulation vector"),
    0x00FFF6: ("brk_emu", "BRK emulation vector"),
    0x00FFF8: ("abort_emu", "ABORT emulation vector"),
}


def canonical_addr(off):
    """Canonical fast-mirror CPU address for a LoROM file offset."""
    bank = off >> 15
    return ((0x80 | bank) << 16) | (0x8000 | (off & 0x7FFF))


def load_coverage(path):
    data = open(path, "rb").read()
    if len(data) != 0x100000 * COV_REC.size:
        raise SystemExit(f"coverage_ext size mismatch: {len(data)}")
    out = {}
    for off, rec in enumerate(COV_REC.iter_unpack(data)):
        first, hits, for_, fand, mor, mand, op, bank_first, _pad = rec
        if hits:
            out[off] = dict(first=first, hits=hits, flags_or=for_, flags_and=fand,
                            misc_or=mor, misc_and=mand, opcode=op, bank_first=bank_first)
    return out


def s8(v):
    return v - 0x100 if v & 0x80 else v


def s16(v):
    return v - 0x10000 if v & 0x8000 else v
def decode_one(rom, off, flags):
    """Decode instruction at file offset with given flags byte. Returns dict or None."""
    op = rom[off]
    mnem, mode = ops.OPCODES[op]
    mf = bool(flags & 0x80)   # M flag set -> 8-bit A
    xf = bool(flags & 0x40)   # X flag set -> 8-bit X/Y
    n = ops.length_for(op, mf, xf)
    if off + n > len(rom):
        return None
    b = rom[off:off + n]
    pc = 0x8000 | (off & 0x7FFF)
    suffix = ""
    operand = ""
    target = None
    if mode == "immM":
        suffix = ".b" if mf else ".w"
        val = b[1] if mf else (b[1] | (b[2] << 8))
        operand = ("#$%02x" % val) if mf else ("#$%04x" % val)
    elif mode == "immX":
        suffix = ".b" if xf else ".w"
        val = b[1] if xf else (b[1] | (b[2] << 8))
        operand = ("#$%02x" % val) if xf else ("#$%04x" % val)
    elif mode == "imm8":
        operand = "#$%02x" % b[1]
    elif mode == "acc":
        operand = "a"
    elif mode == "imp":
        operand = ""
    elif mode in ("dp", "dpx", "dpy", "dps", "idp", "idpx", "idpy", "idpsy", "ildp", "ildpy"):
        v = b[1]
        operand = {
            "dp": "$%02x" % v, "dpx": "$%02x,x" % v, "dpy": "$%02x,y" % v, "dps": "$%02x,s" % v,
            "idp": "($%02x)" % v, "idpx": "($%02x,x)" % v, "idpy": "($%02x),y" % v,
            "idpsy": "($%02x,s),y" % v, "ildp": "[$%02x]" % v, "ildpy": "[$%02x],y" % v,
        }[mode]
    elif mode in ("abs", "absx", "absy", "iabs", "iabsx", "ilabs"):
        w = b[1] | (b[2] << 8)
        operand = {
            "abs": "$%04x" % w, "absx": "$%04x,x" % w, "absy": "$%04x,y" % w,
            "iabs": "($%04x)" % w, "iabsx": "($%04x,x)" % w, "ilabs": "[$%04x]" % w,
        }[mode]
        if mode == "abs":
            target = (pc & 0xFF0000) | w
    elif mode == "long":
        lv = b[1] | (b[2] << 8) | (b[3] << 16)
        operand = "$%06x" % lv
        target = lv
    elif mode == "longx":
        lv = b[1] | (b[2] << 8) | (b[3] << 16)
        operand = "$%06x,x" % lv
    elif mode == "rel8":
        target = (pc + 2 + s8(b[1])) & 0xFFFF
        operand = "$%04x" % target
        target = (pc & 0xFF0000) | target
    elif mode == "rel16":
        rel = s16(b[1] | (b[2] << 8))
        target = (pc + 3 + rel) & 0xFFFF
        operand = "$%04x" % target
        target = (pc & 0xFF0000) | target
    elif mode == "mv":
        operand = "$%02x,$%02x" % (b[1], b[2])
    else:
        raise SystemExit(f"unhandled mode {mode} for opcode {op:02x}")
    return dict(off=off, opcode=op, mnem=mnem, mode=mode, length=n, mf=mf, xf=xf,
                suffix=suffix, operand=operand, target=target,
                canonical=canonical_addr(off))


def decode_coverage(rom, cov):
    """Decode all executed instruction starts. Returns (decoded, claimed, conflicts, flag_conflicts)."""
    claimed = bytearray(len(rom))  # 0 none, 1 instruction start, 2 operand byte
    decoded = {}
    conflicts = []
    flag_conflicts = []
    for off in sorted(cov):
        rec = cov[off]
        if (rec["flags_or"] ^ rec["flags_and"]) & 0xC0:
            flag_conflicts.append(off)
        flags = rec["flags_and"]
        if claimed[off] != 0:
            conflicts.append(dict(off=off, kind="start-inside-claimed",
                                  claimed_as=int(claimed[off]),
                                  first_hit=rec["first"], hits=rec["hits"]))
            continue
        dec = decode_one(rom, off, flags)
        if dec is None:
            conflicts.append(dict(off=off, kind="decode-failed", first_hit=rec["first"], hits=rec["hits"]))
            continue
        bank_end = ((off >> 15) + 1) << 15
        if off + dec["length"] > bank_end:
            conflicts.append(dict(off=off, kind="crosses-bank-window", length=dec["length"]))
            continue
        if any(claimed[i] for i in range(off, off + dec["length"])):
            conflicts.append(dict(off=off, kind="operand-overlap", length=dec["length"]))
            continue
        claimed[off] = 1
        for i in range(off + 1, off + dec["length"]):
            claimed[i] = 2
        dec["flags"] = flags
        dec["first"] = rec["first"]
        dec["hits"] = rec["hits"]
        dec["bank_first"] = rec["bank_first"]
        decoded[off] = dec
    return decoded, claimed, conflicts, flag_conflicts


def build_target_labels(decoded):
    """Collect targets referenced by decoded control-flow instructions."""
    targets = set()
    for off, d in decoded.items():
        if d["target"] is None:
            continue
        t = d["target"]
        bank = t >> 16
        addr16 = t & 0xFFFF
        if bank < 0x40:
            t = ((bank | 0x80) << 16) | addr16
        targets.add(t)
    return targets

def normalize_target_label(t):
    bank = t >> 16
    addr16 = t & 0xFFFF
    if bank < 0x40:
        t = ((bank | 0x80) << 16) | addr16
    return t


def vector_special_labels(rom):
    special = {}
    vectors = {}
    for addr24, (name, desc) in VECTORS.items():
        roff = (((addr24 >> 16) & 0x7F) << 15) | (addr24 & 0x7FFF)
        v = struct.unpack_from("<H", rom, roff)[0]
        vectors[name] = dict(desc=desc, value=v, canonical=(0x80 << 16) | v)
        special[(0x80 << 16) | v] = name
    return special, vectors


def build_labels(decoded, targets, special):
    labels = {}
    for off, d in decoded.items():
        can = d["canonical"]
        if can in special:
            name = special[can]
        elif can in targets:
            name = "sub_%06X" % can
        else:
            name = "loc_%06X" % can
        labels[can] = name
        d["label"] = name
    return labels


def emit_asm(rom, decoded, outdir):
    os.makedirs(outdir, exist_ok=True)
    labels = {d["canonical"]: d["label"] for d in decoded.values()}
    bank_count = (len(rom) + 0x7FFF) // 0x8000
    written = []
    for b in range(bank_count):
        start = b * 0x8000
        end = min(start + 0x8000, len(rom))
        canon_bank = 0x80 | b
        lines = [
            f"; Bank {b:02d} (LoROM window) ROM file 0x{start:06X}-0x{end - 1:06X}, "
            f"canonical CPU $%02X:8000-$%02X:FFFF" % (canon_bank, canon_bank),
            "; Syntax: lda.b/lda.w for M/X immediates; $xx=direct page, $xxxx=absolute, $xxxxxx=long.",
            "; MVN/MVP operands are printed in encoded byte order. Comments start with ';'.",
            f".bank ${b:02X}",
            ".org $8000",
        ]
        off = start
        prev_was_code = False
        while off < end:
            if off in decoded:
                d = decoded[off]
                emit_label = (off == start) or (not prev_was_code) or (not d["label"].startswith("loc_"))
                if emit_label:
                    lines.append(f"{d['label']}:")
                ins = (d["mnem"] + d["suffix"] + (" " + d["operand"] if d["operand"] else "")).strip()
                comment = ""
                if d["target"] is not None:
                    tl = labels.get(normalize_target_label(d["target"]))
                    if tl is not None:
                        comment = f"  ; -> {tl}"
                lines.append(f"    {ins}{comment}")
                off += d["length"]
                prev_was_code = True
            else:
                run_end = min(off + 16, end)
                for cand in range(off + 1, run_end):
                    if cand in decoded:
                        run_end = cand
                        break
                bs = rom[off:run_end]
                lines.append("    .byte " + ",".join(f"${x:02x}" for x in bs) + f"  ; file 0x{off:06X}")
                off = run_end
                prev_was_code = False
        path = os.path.join(outdir, f"bank_{b:02d}.asm")
        with open(path, "w") as f:
            f.write("\n".join(lines) + "\n")
        written.append(path)
    return written
def addr24_to_off(addr, rom_size):
    """Map a 24-bit bus address to a ROM file offset, or None if it is not ROM."""
    bank = (addr >> 16) & 0xFF
    a = addr & 0xFFFF
    b = bank & 0x7F
    if a >= 0x8000 or b >= 0x40:
        return ((b << 15) | (a & 0x7FFF)) & (rom_size - 1)
    return None


def instr_successors(rom, dec, flags):
    """Static control-flow successors as list of (file_off, flags_after).

    flags uses the harness packing: bit7=mf, bit6=xf. Stops on constructs whose
    flags/targets are not statically known (PLP, RTI, XCE, indirect jumps).
    """
    off = dec["off"]
    op = dec["opcode"]
    mnem, mode = ops.OPCODES[op]
    n = dec["length"]
    rom_size = len(rom)
    flags_out = flags
    if mnem == "rep" and mode == "imm8":
        imm = rom[off + 1]
        if imm & 0x20:
            flags_out &= ~0x80
        if imm & 0x10:
            flags_out &= ~0x40
    elif mnem == "sep" and mode == "imm8":
        imm = rom[off + 1]
        if imm & 0x20:
            flags_out |= 0x80
        if imm & 0x10:
            flags_out |= 0x40

    def local_target_off(t16):
        bank = 0x80 | (off >> 15)
        return addr24_to_off((bank << 16) | (t16 & 0xFFFF), rom_size)

    def fallthrough():
        no = off + n
        if (no >> 15) != (off >> 15) or no >= rom_size:
            return None
        return no

    succ = []

    def add(t_off):
        if t_off is not None:
            succ.append((t_off, flags_out))

    if mnem in ("rts", "rtl", "rti", "stp", "wai", "plp", "xce", "brk", "cop", "wdm"):
        return succ
    if mnem in ("jmp", "jml"):
        if dec["target"] is not None:
            if mode == "abs":
                add(local_target_off(dec["target"]))
            elif mode == "long":
                add(addr24_to_off(dec["target"], rom_size))
        return succ
    if mnem in ("jsr", "jsl"):
        if mode == "abs":
            add(local_target_off(dec["target"]))
        elif mode == "long":
            add(addr24_to_off(dec["target"], rom_size))
        add(fallthrough())
        return succ
    if mnem == "per":
        add(fallthrough())
        return succ
    if mode in ("rel8", "rel16"):
        if dec["target"] is not None:
            add(local_target_off(dec["target"]))
        if mnem not in ("bra", "brl"):
            add(fallthrough())
        return succ
    add(fallthrough())
    return succ


def decode_program(rom, cov):
    """Trace-seeded recursive-descent decode with static expansion."""
    claimed = bytearray(len(rom))  # 0 none, 1 instruction start, 2 operand byte
    decoded = {}
    conflicts = []
    flag_conflicts = []
    trace_flag_conflicts = []
    propagation_conflicts = []
    for off in sorted(cov):
        rec = cov[off]
        if (rec["flags_or"] ^ rec["flags_and"]) & 0xC0:
            trace_flag_conflicts.append(off)
        flags = rec["flags_and"]
        if claimed[off] != 0:
            conflicts.append(dict(off=off, kind="start-inside-claimed",
                                  claimed_as=int(claimed[off]),
                                  first_hit=rec["first"], hits=rec["hits"]))
            continue
        dec = decode_one(rom, off, flags)
        if dec is None:
            conflicts.append(dict(off=off, kind="decode-failed", first_hit=rec["first"], hits=rec["hits"]))
            continue
        bank_end = ((off >> 15) + 1) << 15
        if off + dec["length"] > bank_end:
            conflicts.append(dict(off=off, kind="crosses-bank-window", length=dec["length"]))
            continue
        if any(claimed[i] for i in range(off, off + dec["length"])):
            conflicts.append(dict(off=off, kind="operand-overlap", length=dec["length"]))
            continue
        claimed[off] = 1
        for i in range(off + 1, off + dec["length"]):
            claimed[i] = 2
        dec["flags"] = flags
        dec["first"] = rec["first"]
        dec["hits"] = rec["hits"]
        dec["bank_first"] = rec["bank_first"]
        dec["origin"] = "trace"
        decoded[off] = dec

    pending = deque()
    for off in sorted(decoded):
        d = decoded[off]
        if d["origin"] == "trace":
            rec = cov[off]
            varied = (rec["flags_or"] ^ rec["flags_and"]) & 0xC0
            if varied:
                mnem, mode = ops.OPCODES[d["opcode"]]
                if mnem in ("rep", "sep") and mode == "imm8":
                    imm = rom[off + 1]
                    mask = (0x80 if imm & 0x20 else 0) | (0x40 if imm & 0x10 else 0)
                    varied &= ~mask
            if varied:
                # Incoming M/X is ambiguous here; do not guess static successors.
                continue
        for t_off, fl in instr_successors(rom, d, d["flags"]):
            pending.append((t_off, fl))

    while pending:
        off, flags = pending.popleft()
        if off in decoded:
            d = decoded[off]
            if (d["flags"] & 0xC0) != (flags & 0xC0):
                em, eo = ops.OPCODES[d["opcode"]]
                propagation_conflicts.append(dict(off=off, existing_mx=d["flags"] & 0xC0,
                                                  candidate_mx=flags & 0xC0, origin=d["origin"],
                                                  length_sensitive=(eo in ("immM", "immX"))))
            continue
        if claimed[off] != 0:
            conflicts.append(dict(off=off, kind="static-target-inside-claimed",
                                  claimed_as=int(claimed[off])))
            continue
        dec = decode_one(rom, off, flags)
        if dec is None:
            continue
        bank_end = ((off >> 15) + 1) << 15
        if off + dec["length"] > bank_end:
            conflicts.append(dict(off=off, kind="static-crosses-bank-window", length=dec["length"]))
            continue
        if any(claimed[i] for i in range(off, off + dec["length"])):
            conflicts.append(dict(off=off, kind="static-operand-overlap", length=dec["length"]))
            continue
        claimed[off] = 1
        for i in range(off + 1, off + dec["length"]):
            claimed[i] = 2
        dec["flags"] = flags
        dec["first"] = None
        dec["hits"] = 0
        dec["bank_first"] = None
        dec["origin"] = "static"
        decoded[off] = dec
        for t_off, fl in instr_successors(rom, dec, flags):
            pending.append((t_off, fl))

    return decoded, claimed, conflicts, trace_flag_conflicts, propagation_conflicts




def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", required=True)
    ap.add_argument("--cov-ext", required=True)
    ap.add_argument("--out-asm", required=True)
    ap.add_argument("--out-report", required=True)
    ap.add_argument("--symbols", required=True)
    args = ap.parse_args()

    rom = open(args.rom, "rb").read()
    cov = load_coverage(args.cov_ext)
    decoded, claimed, conflicts, trace_flag_conflicts, propagation_conflicts = decode_program(rom, cov)
    targets = build_target_labels(decoded)
    special, vectors = vector_special_labels(rom)
    build_labels(decoded, targets, special)
    emit_asm(rom, decoded, args.out_asm)

    os.makedirs(os.path.dirname(args.symbols) or ".", exist_ok=True)
    with open(args.symbols, "w") as f:
        f.write("; Shadowrun (USA) symbol list generated by tools/disasm65816.py\n")
        f.write("; Canonical addresses use the fast-mirror bank ($80|window).\n")
        for name, v in vectors.items():
            f.write(f"; vector {name}: ${v['value']:04X} ({v['desc']})\n")
        for off in sorted(decoded):
            d = decoded[off]
            if d["origin"] == "trace":
                extra = f"origin=trace hits={d['hits']} firstFrame={d['first']}"
            else:
                extra = "origin=static"
            f.write(f"{d['label']} = ${d['canonical']:06X}  ; file 0x{off:06X} "
                    f"op={d['opcode']:02X} {extra}\n")

    code_bytes = sum(d["length"] for d in decoded.values())
    trace_instr = sum(1 for d in decoded.values() if d["origin"] == "trace")
    static_instr = len(decoded) - trace_instr
    bank_stats = {}
    for off, d in decoded.items():
        b = off >> 15
        st = bank_stats.setdefault(b, dict(instructions=0, trace=0, static=0, code_bytes=0, data_bytes=0))
        st["instructions"] += 1
        st["trace" if d["origin"] == "trace" else "static"] += 1
        st["code_bytes"] += d["length"]
    for b, st in bank_stats.items():
        bank_len = min(0x8000, len(rom) - b * 0x8000)
        st["data_bytes"] = bank_len - st["code_bytes"]

    trace_len_conflicts = [o for o in trace_flag_conflicts
                           if ops.OPCODES[rom[o]][1] in ("immM", "immX")]
    prop_len_conflicts = [c for c in propagation_conflicts if c.get("length_sensitive")]
    canonical_set = {d["canonical"] for d in decoded.values()}

    report = dict(
        rom_size=len(rom),
        executed_starts=len(cov),
        decoded_instructions=len(decoded),
        trace_instructions=trace_instr,
        static_instructions=static_instr,
        code_bytes=code_bytes,
        data_bytes=len(rom) - code_bytes,
        conflicts=conflicts,
        trace_flag_variation_count=len(trace_flag_conflicts),
        trace_flag_variation_addresses=[hex(o) for o in trace_flag_conflicts[:100]],
        trace_flag_length_conflict_count=len(trace_len_conflicts),
        trace_flag_length_conflict_addresses=[hex(o) for o in trace_len_conflicts[:100]],
        propagation_conflict_count=len(propagation_conflicts),
        propagation_length_conflict_count=len(prop_len_conflicts),
        propagation_length_conflicts=prop_len_conflicts[:100],
        propagation_conflicts_non_length=len(propagation_conflicts) - len(prop_len_conflicts),
        bank_stats={str(k): v for k, v in sorted(bank_stats.items())},
        vectors={k: dict(value=hex(v["value"]), canonical=hex(v["canonical"]), desc=v["desc"],
                         executed=(v["canonical"] in canonical_set))
                 for k, v in vectors.items()},
        target_label_count=len(targets),
    )
    os.makedirs(os.path.dirname(args.out_report) or ".", exist_ok=True)
    with open(args.out_report, "w") as f:
        json.dump(report, f, indent=2)

    print(f"executed starts: {len(cov)}")
    print(f"decoded instructions: {len(decoded)} (trace={trace_instr}, static={static_instr})")
    print(f"code bytes: {code_bytes} ({code_bytes * 100.0 / len(rom):.2f}% of ROM), "
          f"data bytes: {len(rom) - code_bytes}")
    print(f"decode conflicts: {len(conflicts)}; trace flag variations: {len(trace_flag_conflicts)} "
          f"(length-sensitive: {len(trace_len_conflicts)}); propagation conflicts: {len(propagation_conflicts)} "
          f"(length-sensitive: {len(prop_len_conflicts)})")
    for b, st in sorted(bank_stats.items()):
        print(f"  bank {b:02d}: {st['instructions']} instrs (trace {st['trace']}, static {st['static']}), "
              f"{st['code_bytes']} code bytes, {st['data_bytes']} data bytes")
    print("vectors:")
    for k, v in vectors.items():
        mark = "EXEC" if v["canonical"] in canonical_set else "    "
        print(f"  {mark} {k:12s} ${v['value']:04X} -> canonical ${v['canonical']:06X} ({v['desc']})")


if __name__ == "__main__":
    main()

