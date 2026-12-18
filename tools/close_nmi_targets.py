#!/usr/bin/env python3
"""Append runtime-installed NMI handler targets to the native routine list.

`$81EBD7` executes streamed setup chunks. Command 2 (`$81EC03`) stores a 24-bit
handler pointer into DP $6E/$70; the interrupt trampoline `$80C11F` then does
`JML [$006E]` every frame. Those handlers are selected by script/game mode, so
they are not direct JSR/JSL targets and profiled scenarios can miss them (e.g.
the unskipped intro movie installs `$81DC69`).

A command-2 chunk is encoded as:

    02 <addr_lo> <addr_hi> 81 00

Scanning the ROM for that pattern finds every handler stream, including those
reachable through the `$81F44E` table. Targets are registered with the default
P=00 (16-bit A/X), matching the interrupt trampoline's `REP #$30` state.

Usage: close_nmi_targets.py <rom> <routines.txt>
"""
import sys


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    rom_path, list_path = sys.argv[1], sys.argv[2]
    rom = open(rom_path, "rb").read()
    if len(rom) % 1024 == 512:
        rom = rom[512:]

    lines = open(list_path).read().splitlines()
    have = set()
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if tok:
            have.add(tok[0].upper())

    targets = []
    seen = set()
    for i in range(len(rom) - 4):
        if (rom[i] == 0x02 and rom[i + 3] == 0x81 and rom[i + 4] == 0x00):
            low = rom[i + 1] | (rom[i + 2] << 8)
            if low < 0x8000:
                continue
            addr = 0x810000 | low
            if addr not in seen:
                seen.add(addr)
                targets.append(addr)

    added = 0
    for addr in targets:
        name = f"{addr:06X}"
        if name in have:
            continue
        lines.append(f"{name} 00 JSL")
        have.add(name)
        added += 1
        print(f"close_nmi_targets: appended NMI handler ${name}")

    open(list_path, "w").write("\n".join(lines) + "\n")
    print(f"close_nmi_targets: appended {added} NMI handlers ({len(have)} total)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
