#!/usr/bin/env python3
"""Append targets of 16-bit JMP (abs,X) jump tables to the native routine list.

The lifter emits a dispatch such as:

    func_table_call_jsr(0x800000u | g_rd16_chk(0x800000u |
                        (uint16_t)(0xB070 + g_cpu.X)));

Those table targets are not literal direct calls, so close_native_targets.py
cannot see them. In strict native mode a missing entry is fatal (e.g.
$80B052 when leaving the first area, $81CF89 in the metro station). This tool
finds each jump-table base, uses the next known routine address (or an
explicit entry count when the table is followed by data) as the table end,
reads all 16-bit target entries from the ROM, and appends any target not
already in the list. Targets already registered by vm_gen.c's
`vm_register_all` are skipped because the VM is lifted as one shared state
machine.

Usage:
  close_indirect_targets.py <rom> <routines.txt> <gen.c> [more.c ...]
"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "third_party", "snesrecomp", "tools"))
import disasm65816 as d66  # noqa: E402

TABLE_RE = re.compile(
    r"func_table_call(?:_jsr)?\(\s*"
    r"(?:0x([0-9A-Fa-f]{6})u?\s*\|\s*)?"
    r"g_rd16_chk\(\s*(?:0x([0-9A-Fa-f]{6})u?\s*\|\s*)?"
    r"\(uint16_t\)\(\s*0x([0-9A-Fa-f]{4,6})\s*\+\s*g_cpu\.X\s*\)\s*\)\s*\)"
)
VM_REG_RE = re.compile(
    r"func_table_register\(\s*0x([0-9A-Fa-f]{6})[uU]?\s*,\s*vm_entry_"
)
# Some tables are immediately followed by data tables instead of code, so the
# next-routine heuristic would overread into data. Entry counts are explicit
# for those tables.
TABLE_ENTRY_COUNTS = {
    0x81D3DC: 6,  # $81CF2F's $1E state dispatch, followed by $D3E8 data table
}


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 1
    rom_path, list_path = sys.argv[1], sys.argv[2]
    gen_paths = sys.argv[3:]

    rom = open(rom_path, "rb").read()
    if len(rom) % 1024 == 512:
        rom = rom[512:]
    d66.detect_mapping(rom)

    lines = open(list_path).read().splitlines()
    have = set()
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if tok:
            have.add(tok[0].upper())

    vm_registered = set()
    table_bases = set()
    for path in gen_paths:
        text = open(path).read()
        for m in VM_REG_RE.finditer(text):
            vm_registered.add(m.group(1).upper())
        for m in TABLE_RE.finditer(text):
            prefix = m.group(1) or m.group(2)
            offset = int(m.group(3), 16)
            if offset > 0xFFFF:
                base = offset
            elif prefix is not None:
                base = (int(prefix, 16) & 0xFF0000) | offset
            else:
                base = 0x800000 | offset
            table_bases.add(base)

    entries = sorted(int(a, 16) for a in have)
    added = 0
    for base in sorted(table_bases):
        bank = (base >> 16) & 0xFF
        addr = base & 0xFFFF
        n = TABLE_ENTRY_COUNTS.get(base)
        if n is None:
            # A jump table sits between code blocks; the next known routine
            # marks its end. Tables in this game are all small (<= 0x1000 bytes).
            next_e = next((e for e in entries
                           if e > base and (e >> 16) == bank and e - base <= 0x1000),
                          None)
            if next_e is None:
                print(f"close_indirect_targets: no end marker for table ${base:06X}, skipped")
                continue
            n = (next_e - base) // 2
        if n <= 0 or n > 512:
            continue
        targets = []
        for i in range(n):
            lo = d66.rom_read(rom, bank, (addr + 2 * i) & 0xFFFF)
            hi = d66.rom_read(rom, bank, (addr + 2 * i + 1) & 0xFFFF)
            targets.append(lo | (hi << 8))
        new_for_table = []
        for t in targets:
            if not (0x8000 <= t <= 0xFFFF):
                continue
            cand = (bank << 16) | t
            cand_s = f"{cand:06X}"
            if cand_s in have or cand_s in vm_registered:
                continue
            lines.append(f"{cand_s} 00 JSR")
            have.add(cand_s)
            new_for_table.append(cand_s)
            added += 1
        if new_for_table:
            print(f"close_indirect_targets: table ${base:06X} +{len(new_for_table)}: "
                  + " ".join(new_for_table))
        entries = sorted(int(a, 16) for a in have)

    open(list_path, "w").write("\n".join(lines) + "\n")
    print(f"close_indirect_targets: appended {added} jump-table targets ({len(have)} total)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
