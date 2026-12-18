#!/usr/bin/env python3
"""Emit snesrecomp intercept/validate registration C from a routine list and autogen output."""
import argparse
import re

WRITE_RE = re.compile(r"\bg_wr(?:8|16|24)?\s*\(|func_table_call|g_push|g_pull|recomp_set_redirect")
# APU port waits can block for whole frames (SPC upload/handshake); a native body
# cannot stop at a vblank boundary, so such loops must stay genuine in the hybrid.
# Short PPU/joypad status waits ($4212 auto-joy busy, H/V blank) are left native
# because recomp_tick advances that hardware within a handful of scanlines.
APU_READ_RE = re.compile(r"\bg_(?:rd(?:8|16)?|abs)\s*\(\s*0x214[0-3]")
MNEM_RE = re.compile(r"/\* [0-9A-F]{4} ([A-Z]{3}) \*/")
MUTATORS = {"INX", "INY", "DEX", "DEY", "INC", "DEC", "TAX", "TAY", "TXA", "TYA",
            "TXY", "TYX", "TSX", "TSY", "TCS", "TSC", "TCD", "TDC", "XBA",
            "ASL", "LSR", "ROL", "ROR", "ADC", "SBC", "EOR"}


def spin_loop_labels(body):
    """Return polling-loop labels that would run across frame/NMI boundaries."""
    lines = body.splitlines()
    spins = set()
    for i, line in enumerate(lines):
        m = re.match(r"\s*(L_[0-9A-F]{4}):;", line)
        if not m:
            continue
        label = m.group(1)
        chunk_lines = []
        found_back = False
        for nxt in lines[i + 1:]:
            chunk_lines.append(nxt)
            if re.search(r"\bgoto\s+" + label + r";", nxt):
                found_back = True
                break
        if not found_back:
            continue
        chunk = "\n".join(chunk_lines)
        if WRITE_RE.search(chunk):
            continue
        has_ram_read = ("0x7E" in chunk or "0x7F" in chunk or "g_dp(" in chunk or
                        "g_dpx(" in chunk or "g_dpy(" in chunk or "g_sr(" in chunk or
                        "g_abs(0x0" in chunk or "g_abs(0x1" in chunk)
        # Finite loops that mutate an index/counter/accumulator are not pure
        # polls waiting on an interrupt; only zero-write, state-unchanged loops
        # can deadlock or span a frame while waiting.
        if any(m in MUTATORS for m in MNEM_RE.findall(chunk)):
            continue
        if has_ram_read or APU_READ_RE.search(chunk):
            spins.add(label)
    return spins


CALL_RE = re.compile(r"func_table_call(?:_jsr|_jsl)?\s*\(")
LITERAL_CALL_RE = re.compile(r"^0x([0-9A-Fa-f]{6})u?$")


def parse_callees(body):
    """Literal func_table_call targets; ignore dynamic `0x800000 | g_rd...` dispatches."""
    out = set()
    for m in CALL_RE.finditer(body):
        start = m.end()
        depth, i = 1, start
        while i < len(body) and depth:
            if body[i] == "(":
                depth += 1
            elif body[i] == ")":
                depth -= 1
            i += 1
        arg = body[start:i - 1].strip()
        lm = LITERAL_CALL_RE.match(arg)
        if lm:
            out.add(int(lm.group(1), 16))
        elif re.match(r"^0x[0-9A-Fa-f]+", arg):
            # Dynamic jump-table dispatch built on an address base (e.g.
            # 0x800000 | g_rd16(...)): keep caller pruned until all table
            # targets are translated.
            out.add(0xFFFFFFFF)
        # Pointer-variable trampolines like func_table_call(g_rd24(0x006E))
        # are intentionally dynamic handlers (e.g. the NMI frame trampoline);
        # they stay usable via the dispatch table/interpreter fallback.
    return out


def load_generated(gen_c):
    """Return dict addr -> dict(spin, callees) for generated functions."""
    text = open(gen_c).read()
    out = {}
    parts = re.split(r"void gen_([0-9A-Fa-f]{6})\s*\(void\)\s*\{", text)
    for i in range(1, len(parts), 2):
        addr = int(parts[i], 16)
        body = parts[i + 1].split("\n}\n", 1)[0]
        callees = parse_callees(body)
        out[addr] = dict(spin=bool(spin_loop_labels(body)),
                         block_move=("g_mvn(" in body or "g_mvp(" in body),
                         callees=callees)
    return out


def compute_usable(generated, allow_spin=False, allow_block_move=False):
    """Drop poll loops, block moves, and transitive callers of unusable code."""
    unusable = set()
    for addr, info in generated.items():
        if info["spin"] and not allow_spin:
            unusable.add(addr)
        if info.get("block_move") and not allow_block_move:
            unusable.add(addr)
        for c in info["callees"]:
            if c not in generated:
                unusable.add(addr)
    changed = True
    while changed:
        changed = False
        for addr, info in generated.items():
            if addr in unusable:
                continue
            if any(c in unusable for c in info["callees"]):
                unusable.add(addr)
                changed = True
    return set(generated) - unusable, unusable


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--list", required=True)
    ap.add_argument("--gen-c", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--max-intercept", type=int, default=512)
    ap.add_argument("--max-validate", type=int, default=64)
    ap.add_argument("--include-unsafe", action="store_true")
    ap.add_argument("--spin-yielded", "--allow-spin", dest="spin_yielded", action="store_true",
                    help="keep poll/APU loops usable (safe with frame-aware suspension, or with yield patches)")
    ap.add_argument("--allow-block-move", dest="allow_block_move", action="store_true",
                    help="keep MVN/MVP routines usable (requires per-byte suspension support)")
    ap.add_argument("--force-prune", action="append", default=[], metavar="ADDR",
                    help="force a routine (and transitive callers) to stay genuine")
    args = ap.parse_args()

    generated = load_generated(args.gen_c)
    usable, unusable = compute_usable(generated, allow_spin=args.spin_yielded,
                                      allow_block_move=args.allow_block_move)
    if args.force_prune:
        for a in args.force_prune:
            unusable.add(int(a, 16))
        changed = True
        while changed:
            changed = False
            for a, info in generated.items():
                if a not in unusable and any(c in unusable for c in info["callees"]):
                    unusable.add(a)
                    changed = True
        usable = set(generated) - unusable
    skipped_spin = sorted(a for a, i in generated.items() if i["spin"])
    if args.include_unsafe:
        usable = set(generated)

    routines = []
    for line in open(args.list):
        line = line.split("#", 1)[0].split()
        if len(line) < 3:
            continue
        addr = int(line[0], 16)
        is_long = line[2].upper() == "JSL"
        if addr in usable:
            routines.append((addr, is_long))

    with open(args.out, "w") as f:
        f.write("/* Registration glue generated from profiled routine list (derived from ROM). */\n")
        f.write(f"/* spin loops ({len(skipped_spin)}): " +
                ", ".join(f"${a:06X}" for a in skipped_spin) + " */\n")
        f.write(f"/* call-graph-pruned total ({len(unusable)}): " +
                ", ".join(f"${a:06X}" for a in sorted(unusable)) + " */\n")
        f.write("#include <snesrecomp/snesrecomp.h>\n\n")
        for addr in sorted(usable):
            f.write(f"void gen_{addr:06X}(void);\n")
        f.write("\n/* Function-table registration for only the safe translated routines. */\n")
        f.write("void gen_register_usable(void) {\n")
        for addr in sorted(usable):
            f.write(f"    func_table_register(0x{addr:06X}u, gen_{addr:06X});\n")
        f.write("}\n\n")
        f.write("void gen_intercept_register_all(void) {\n")
        for addr, is_long in routines[:args.max_intercept]:
            f.write(f"    recomp_timed_add_intercept(0x{addr:06X}u, {'true' if is_long else 'false'});\n")
        f.write("}\n\n")
        f.write("void gen_validate_register_all(void) {\n")
        # Poll loops wait for an interrupt/hardware event that lockstep
        # validation does not service while running the native body; skip them
        # here (they are still active in normal timed execution).
        validate_routines = [r for r in routines if not generated.get(r[0], {}).get("spin")]
        for addr, is_long in validate_routines[:args.max_validate]:
            f.write(f"    recomp_timed_add_validate(0x{addr:06X}u, {'true' if is_long else 'false'});\n")
        f.write("}\n")
        # Undo autogen's all-routines registration: it must not register unsafe bodies.
        f.write("\n/* Gen registration is handled by gen_register_usable(); gen_register_all is unused. */\n")
    print(f"generated={len(generated)}; spin={len(skipped_spin)}; call-graph-pruned={len(unusable)}; "
          f"usable={len(usable)}; intercepts={min(len(routines), args.max_intercept)}; "
          f"validates={min(len(routines), args.max_validate)}")
    print("spin:", ", ".join(f"${a:06X}" for a in skipped_spin))


if __name__ == "__main__":
    main()


