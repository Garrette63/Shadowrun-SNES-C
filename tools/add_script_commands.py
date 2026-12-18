#!/usr/bin/env python3
"""Append Shadowrun's script command dispatch table entries to a routine list.

The script VM's `$F4F9` indirect dispatcher reads 16-bit routine addresses from
bank `$82` table `$D604`, indexed by script command id. Seeding those targets
into the native lift list makes every script command native, even commands not
reached by a particular profiling scenario.

Usage: add_script_commands.py <rom> <routines.txt> [out.txt]
"""
import sys


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 1
    rom_path, in_path = sys.argv[1], sys.argv[2]
    out_path = sys.argv[3] if len(sys.argv) == 4 else in_path
    rom = open(rom_path, "rb").read()
    if len(rom) % 1024 == 512:
        rom = rom[512:]

    def rd(bank, addr):
        return rom[((bank & 0x7F) << 15) | (addr & 0x7FFF)]

    def rd16(addr):
        return rd(0x82, addr) | (rd(0x82, addr + 1) << 8)

    lines = open(in_path).read().splitlines()
    have = set()
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if tok:
            have.add(tok[0].upper())
    added = 0
    for off in range(0, 0x200, 2):
        target = rd16(0xD604 + off)
        if not (0x8000 <= target <= 0xFFFF):
            continue
        addr = f"{0x800000 | target:06X}"
        if addr not in have:
            lines.append(f"{addr} 00 JSR")
            have.add(addr)
            added += 1
    open(out_path, "w").write("\n".join(lines) + "\n")
    print(f"add_script_commands: appended {added} targets ({len(have)} total)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
