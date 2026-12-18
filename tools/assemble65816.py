#!/usr/bin/env python3
"""Round-trip assembler for the custom asm syntax emitted by disasm65816.py."""
import argparse
import hashlib
import os
import re
import sys

import opcodes65816 as ops

HEX_TOKEN = re.compile(r"^\$([0-9a-fA-F]+)$")

PATTERNS = [
    (re.compile(r"\$([0-9a-f]{2}),\$([0-9a-f]{2})"), "mv"),
    (re.compile(r"\(\$([0-9a-f]{2}),s\),y"), "idpsy"),
    (re.compile(r"\(\$([0-9a-f]{2}),x\)"), "idpx"),
    (re.compile(r"\(\$([0-9a-f]{2})\),y"), "idpy"),
    (re.compile(r"\(\$([0-9a-f]{2})\)"), "idp"),
    (re.compile(r"\[\$([0-9a-f]{2})\],y"), "ildpy"),
    (re.compile(r"\[\$([0-9a-f]{2})\]"), "ildp"),
    (re.compile(r"\(\$([0-9a-f]{4}),x\)"), "iabsx"),
    (re.compile(r"\(\$([0-9a-f]{4})\)"), "iabs"),
    (re.compile(r"\[\$([0-9a-f]{4})\]"), "ilabs"),
    (re.compile(r"\$([0-9a-f]{2}),s"), "dps"),
    (re.compile(r"\$([0-9a-f]{2}),x"), "dpx"),
    (re.compile(r"\$([0-9a-f]{2}),y"), "dpy"),
    (re.compile(r"\$([0-9a-f]{2})"), "dp"),
    (re.compile(r"\$([0-9a-f]{4}),x"), "absx"),
    (re.compile(r"\$([0-9a-f]{4}),y"), "absy"),
    (re.compile(r"\$([0-9a-f]{4})"), "abs"),
    (re.compile(r"\$([0-9a-f]{6}),x"), "longx"),
    (re.compile(r"\$([0-9a-f]{6})"), "long"),
]

REL8_MNEMS = {"bpl", "bmi", "bvc", "bvs", "bcc", "bcs", "bne", "beq", "bra"}
REL16_MNEMS = {"brl", "per"}
MODE_LEN_BYTES = {
    "dp": 1, "dpx": 1, "dpy": 1, "dps": 1, "idp": 1, "idpx": 1, "idpy": 1, "idpsy": 1,
    "ildp": 1, "ildpy": 1,
    "abs": 2, "absx": 2, "absy": 2, "iabs": 2, "iabsx": 2, "ilabs": 2,
    "long": 3, "longx": 3,
}


def parse_num(tok):
    tok = tok.strip()
    if tok.startswith("$"):
        return int(tok[1:], 16)
    if tok.lower().startswith("0x"):
        return int(tok, 16)
    return int(tok, 10)


def parse_operand(base, suffix, operand, pc):
    """Return (opcode, encoded_bytes) for one instruction."""
    operand = re.sub(r"\s+", "", operand.lower())
    if operand == "":
        if (base, "imp") not in ops.BY_MNEM_MODE:
            raise ValueError(f"{base}: no implied form")
        return ops.BY_MNEM_MODE[(base, "imp")], bytes([ops.BY_MNEM_MODE[(base, "imp")]])
    if operand == "a":
        key = (base, "acc")
        if key not in ops.BY_MNEM_MODE:
            raise ValueError(f"{base}: no accumulator form")
        return ops.BY_MNEM_MODE[key], bytes([ops.BY_MNEM_MODE[key]])
    if operand.startswith("#"):
        modes = [mo for mo, op in ops.BY_MNEM[base] if mo in ("imm8", "immM", "immX")]
        if not modes:
            raise ValueError(f"{base}: no immediate form")
        mode = modes[0]
        raw = operand[1:]
        val = parse_num(raw)
        if mode == "imm8":
            if suffix not in ("", None):
                raise ValueError(f"{base}: imm8 does not take .{suffix}")
            width = 1
        else:
            if suffix == "b":
                width = 1
            elif suffix == "w":
                width = 2
            else:
                raise ValueError(f"{base}: immediate needs .b/.w suffix")
        if val < 0 or val >= (1 << (8 * width)):
            raise ValueError(f"{base}: immediate 0x{val:x} does not fit in {width} bytes")
        op = ops.BY_MNEM_MODE[(base, mode)]
        return op, bytes([op]) + val.to_bytes(width, "little")
    if suffix not in ("", None):
        raise ValueError(f"{base}: suffix .{suffix} not allowed here")
    for rx, mode in PATTERNS:
        m = rx.fullmatch(operand)
        if not m:
            continue
        vals = [int(g, 16) for g in m.groups()]
        if mode == "mv":
            op = ops.BY_MNEM_MODE[(base, "mv")]
            return op, bytes([op, vals[0], vals[1]])
        if base in REL8_MNEMS:
            tm = re.compile(r"\$([0-9a-f]{4})").fullmatch(operand)
            if tm:
                target = int(tm.group(1), 16)
                rel = target - (pc + 2)
                if not -128 <= rel <= 127:
                    raise ValueError(f"{base}: rel8 out of range ({rel})")
                op = ops.BY_MNEM_MODE[(base, "rel8")]
                return op, bytes([op, rel & 0xFF])
        if base in REL16_MNEMS:
            tm = re.compile(r"\$([0-9a-f]{4})").fullmatch(operand)
            if tm:
                target = int(tm.group(1), 16)
                rel = target - (pc + 3)
                if not -32768 <= rel <= 32767:
                    raise ValueError(f"{base}: rel16 out of range ({rel})")
                op = ops.BY_MNEM_MODE[(base, "rel16")]
                return op, bytes([op, rel & 0xFF, (rel >> 8) & 0xFF])
        key = (base, mode)
        if key not in ops.BY_MNEM_MODE:
            raise ValueError(f"{base}: no form for mode {mode}")
        op = ops.BY_MNEM_MODE[key]
        v = vals[0]
        if mode in MODE_LEN_BYTES:
            nb = MODE_LEN_BYTES[mode]
            if v >= (1 << (8 * nb)):
                raise ValueError(f"{base}: operand ${v:x} too large for {mode}")
            return op, bytes([op]) + v.to_bytes(nb, "little")
        raise ValueError(f"{base}: unhandled mode {mode}")
    raise ValueError(f"{base}: cannot parse operand '{operand}'")
def put_byte(banks, filled, bank, addr, val):
    if bank is None or bank not in banks:
        raise ValueError("byte written before .bank")
    idx = addr - 0x8000
    if not (0 <= idx < 0x8000):
        raise ValueError(f"address ${addr:04X} outside bank window $8000-$FFFF")
    if filled[bank][idx]:
        raise ValueError(f"duplicate write at bank ${bank:02X}:${addr:04X}")
    banks[bank][idx] = val & 0xFF
    filled[bank][idx] = 1


def assemble_dir(asm_dir):
    banks = {}
    filled = {}
    labels = {}
    files = sorted(f for f in os.listdir(asm_dir) if f.endswith(".asm"))
    if not files:
        raise SystemExit(f"no .asm files in {asm_dir}")
    for fname in files:
        path = os.path.join(asm_dir, fname)
        bank = None
        pc = None
        with open(path) as fh:
            for lineno, raw in enumerate(fh, 1):
                line = raw.split(";", 1)[0].strip()
                if not line:
                    continue
                try:
                    if line.endswith(":"):
                        name = line[:-1].strip()
                        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
                            raise ValueError(f"bad label '{name}'")
                        if name in labels:
                            raise ValueError(f"duplicate label '{name}'")
                        labels[name] = (bank, pc)
                        continue
                    if line.startswith("."):
                        parts = line.split(None, 1)
                        d = parts[0]
                        arg = parts[1].strip() if len(parts) > 1 else ""
                        if d == ".bank":
                            bank = parse_num(arg)
                            if not (0 <= bank <= 255):
                                raise ValueError("bank out of range")
                            banks.setdefault(bank, bytearray(0x8000))
                            filled.setdefault(bank, bytearray(0x8000))
                            pc = 0x8000
                        elif d == ".org":
                            pc = parse_num(arg)
                        elif d == ".byte":
                            if pc is None:
                                raise ValueError(".byte before .org")
                            for tok in arg.split(","):
                                if tok.strip():
                                    put_byte(banks, filled, bank, pc, parse_num(tok))
                                    pc += 1
                        elif d == ".word":
                            if pc is None:
                                raise ValueError(".word before .org")
                            for tok in arg.split(","):
                                if tok.strip():
                                    v = parse_num(tok)
                                    put_byte(banks, filled, bank, pc, v & 0xFF)
                                    put_byte(banks, filled, bank, pc + 1, (v >> 8) & 0xFF)
                                    pc += 2
                        else:
                            raise ValueError(f"unknown directive {d}")
                        continue
                    parts = line.split(None, 1)
                    mtok = parts[0]
                    operand = parts[1] if len(parts) > 1 else ""
                    if "." in mtok:
                        base, suffix = mtok.split(".", 1)
                    else:
                        base, suffix = mtok, None
                    base = base.lower()
                    if base not in ops.BY_MNEM:
                        raise ValueError(f"unknown mnemonic '{base}'")
                    if pc is None:
                        raise ValueError("instruction before .org")
                    _op, enc = parse_operand(base, suffix, operand, pc)
                    for i, b in enumerate(enc):
                        put_byte(banks, filled, bank, pc + i, b)
                    pc += len(enc)
                except Exception as exc:
                    raise SystemExit(f"{path}:{lineno}: {exc}\n  line: {raw.rstrip()}")
    return banks, filled, labels


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--asm-dir", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--rom", help="reference ROM for byte-identical comparison")
    ap.add_argument("--bin-out", help="optional path to dump assembled banks contiguously")
    args = ap.parse_args()

    banks, filled, labels = assemble_dir(args.asm_dir)
    if args.rom:
        ref = open(args.rom, "rb").read()
        nbanks = (len(ref) + 0x7FFF) // 0x8000
    else:
        ref = None
        nbanks = max(banks) + 1
    for b in range(nbanks):
        if b not in banks:
            raise SystemExit(f"missing bank {b:02d} in asm")
        if not all(filled[b]):
            missing = filled[b].index(0)
            raise SystemExit(f"bank {b:02d} has unfilled byte at ${0x8000 + missing:04X}")
    out = bytearray()
    for b in range(nbanks):
        out.extend(banks[b])
    with open(args.out, "wb") as f:
        f.write(out)
    if args.bin_out:
        with open(args.bin_out, "wb") as f:
            f.write(out)
    h_out = hashlib.sha256(out).hexdigest()
    print(f"assembled {nbanks} banks, {len(out)} bytes, {len(labels)} labels")
    print(f"output sha256 {h_out}")
    if ref is not None:
        h_ref = hashlib.sha256(ref).hexdigest()
        print(f"reference sha256 {h_ref}")
        if out == ref:
            print("ROUND-TRIP OK: assembled bytes are identical to reference ROM")
        else:
            n = min(len(out), len(ref))
            diffs = [i for i in range(n) if out[i] != ref[i]]
            print(f"ROUND-TRIP FAILED: {len(diffs)} differing bytes")
            for off in diffs[:20]:
                print(f"  file 0x{off:06X}: asm=0x{out[off]:02X} ref=0x{ref[off]:02X}")
            raise SystemExit(1)


if __name__ == "__main__":
    main()

