#!/usr/bin/env python3
"""65816 opcode table and addressing-mode helpers for the Shadowrun decomp project.

Modes:
  imp acc imm8 immM immX dp dpx dpy dps idp idpx idpy idpsy ildp ildpy
  abs absx absy iabs iabsx ilabs long longx rel8 rel16 mv
immM immediates are 8-bit when the M flag is set (mf=1), else 16-bit.
immX immediates are 8-bit when the X flag is set (xf=1), else 16-bit.
"""

# (mnemonic, mode) for opcodes 0x00..0xFF, rows of 16.
_ROWS = [
 [("brk","imm8"),("ora","idpx"),("cop","imm8"),("ora","dps"),("tsb","dp"),("ora","dp"),("asl","dp"),("ora","ildp"),
  ("php","imp"),("ora","immM"),("asl","acc"),("phd","imp"),("tsb","abs"),("ora","abs"),("asl","abs"),("ora","long")],
 [("bpl","rel8"),("ora","idpy"),("ora","idp"),("ora","idpsy"),("trb","dp"),("ora","dpx"),("asl","dpx"),("ora","ildpy"),
  ("clc","imp"),("ora","absy"),("inc","acc"),("tcs","imp"),("trb","abs"),("ora","absx"),("asl","absx"),("ora","longx")],
 [("jsr","abs"),("and","idpx"),("jsl","long"),("and","dps"),("bit","dp"),("and","dp"),("rol","dp"),("and","ildp"),
  ("plp","imp"),("and","immM"),("rol","acc"),("pld","imp"),("bit","abs"),("and","abs"),("rol","abs"),("and","long")],
 [("bmi","rel8"),("and","idpy"),("and","idp"),("and","idpsy"),("bit","dpx"),("and","dpx"),("rol","dpx"),("and","ildpy"),
  ("sec","imp"),("and","absy"),("dec","acc"),("tsc","imp"),("bit","absx"),("and","absx"),("rol","absx"),("and","longx")],
 [("rti","imp"),("eor","idpx"),("wdm","imm8"),("eor","dps"),("mvp","mv"),("eor","dp"),("lsr","dp"),("eor","ildp"),
  ("pha","imp"),("eor","immM"),("lsr","acc"),("phk","imp"),("jmp","abs"),("eor","abs"),("lsr","abs"),("eor","long")],
 [("bvc","rel8"),("eor","idpy"),("eor","idp"),("eor","idpsy"),("mvn","mv"),("eor","dpx"),("lsr","dpx"),("eor","ildpy"),
  ("cli","imp"),("eor","absy"),("phy","imp"),("tcd","imp"),("jml","long"),("eor","absx"),("lsr","absx"),("eor","longx")],
 [("rts","imp"),("adc","idpx"),("per","rel16"),("adc","dps"),("stz","dp"),("adc","dp"),("ror","dp"),("adc","ildp"),
  ("pla","imp"),("adc","immM"),("ror","acc"),("rtl","imp"),("jmp","iabs"),("adc","abs"),("ror","abs"),("adc","long")],
 [("bvs","rel8"),("adc","idpy"),("adc","idp"),("adc","idpsy"),("stz","dpx"),("adc","dpx"),("ror","dpx"),("adc","ildpy"),
  ("sei","imp"),("adc","absy"),("ply","imp"),("tdc","imp"),("jmp","iabsx"),("adc","absx"),("ror","absx"),("adc","longx")],
 [("bra","rel8"),("sta","idpx"),("brl","rel16"),("sta","dps"),("sty","dp"),("sta","dp"),("stx","dp"),("sta","ildp"),
  ("dey","imp"),("bit","immM"),("txa","imp"),("phb","imp"),("sty","abs"),("sta","abs"),("stx","abs"),("sta","long")],
 [("bcc","rel8"),("sta","idpy"),("sta","idp"),("sta","idpsy"),("sty","dpx"),("sta","dpx"),("stx","dpy"),("sta","ildpy"),
  ("tya","imp"),("sta","absy"),("txs","imp"),("txy","imp"),("stz","abs"),("sta","absx"),("stz","absx"),("sta","longx")],
 [("ldy","immX"),("lda","idpx"),("ldx","immX"),("lda","dps"),("ldy","dp"),("lda","dp"),("ldx","dp"),("lda","ildp"),
  ("tay","imp"),("lda","immM"),("tax","imp"),("plb","imp"),("ldy","abs"),("lda","abs"),("ldx","abs"),("lda","long")],
 [("bcs","rel8"),("lda","idpy"),("lda","idp"),("lda","idpsy"),("ldy","dpx"),("lda","dpx"),("ldx","dpy"),("lda","ildpy"),
  ("clv","imp"),("lda","absy"),("tsx","imp"),("tyx","imp"),("ldy","absx"),("lda","absx"),("ldx","absy"),("lda","longx")],
 [("cpy","immX"),("cmp","idpx"),("rep","imm8"),("cmp","dps"),("cpy","dp"),("cmp","dp"),("dec","dp"),("cmp","ildp"),
  ("iny","imp"),("cmp","immM"),("dex","imp"),("wai","imp"),("cpy","abs"),("cmp","abs"),("dec","abs"),("cmp","long")],
 [("bne","rel8"),("cmp","idpy"),("cmp","idp"),("cmp","idpsy"),("pei","idp"),("cmp","dpx"),("dec","dpx"),("cmp","ildpy"),
  ("cld","imp"),("cmp","absy"),("phx","imp"),("stp","imp"),("jml","ilabs"),("cmp","absx"),("dec","absx"),("cmp","longx")],
 [("cpx","immX"),("sbc","idpx"),("sep","imm8"),("sbc","dps"),("cpx","dp"),("sbc","dp"),("inc","dp"),("sbc","ildp"),
  ("inx","imp"),("sbc","immM"),("nop","imp"),("xba","imp"),("cpx","abs"),("sbc","abs"),("inc","abs"),("sbc","long")],
 [("beq","rel8"),("sbc","idpy"),("sbc","idp"),("sbc","idpsy"),("pea","abs"),("sbc","dpx"),("inc","dpx"),("sbc","ildpy"),
  ("sed","imp"),("sbc","absy"),("plx","imp"),("xce","imp"),("jsr","iabsx"),("sbc","absx"),("inc","absx"),("sbc","longx")],
]

OPCODES = [entry for row in _ROWS for entry in row]
assert len(OPCODES) == 256

BASE_LEN = {
    "imp": 1, "acc": 1, "imm8": 2, "immM": 2, "immX": 2,
    "dp": 2, "dpx": 2, "dpy": 2, "dps": 2,
    "idp": 2, "idpx": 2, "idpy": 2, "idpsy": 2,
    "ildp": 2, "ildpy": 2,
    "abs": 3, "absx": 3, "absy": 3, "iabs": 3, "iabsx": 3, "ilabs": 3,
    "long": 4, "longx": 4,
    "rel8": 2, "rel16": 3, "mv": 3,
}

# Unique lookup by (mnemonic, mode).
BY_MNEM_MODE = {}
BY_MNEM = {}
for _op, (_mn, _mo) in enumerate(OPCODES):
    assert (_mn, _mo) not in BY_MNEM_MODE, (_mn, _mo)
    BY_MNEM_MODE[(_mn, _mo)] = _op
    BY_MNEM.setdefault(_mn, []).append((_mo, _op))


def length_for(opcode, mf=None, xf=None):
    """Instruction length in bytes. mf/xf: True = 8-bit registers (M/X flag set)."""
    _mn, mode = OPCODES[opcode]
    if mode == "immM":
        return 2 if mf else 3
    if mode == "immX":
        return 2 if xf else 3
    return BASE_LEN[mode]


def is_branch(mode):
    return mode in ("rel8", "rel16")


def is_control(opcode):
    _mn, mode = OPCODES[opcode]
    return _mn in ("jmp", "jml", "jsr", "jsl", "rts", "rtl", "rti") or is_branch(mode)
