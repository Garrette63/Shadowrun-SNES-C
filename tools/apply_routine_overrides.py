#!/usr/bin/env python3
"""Apply known entry-state overrides to a native routine list.

Static closure discovers callees without knowing the M/X width at the call
site and appends them with the default P=00 (16-bit A/X). A routine reached
through an in-caller width change must be lifted with the real entry P, or its
immediates and accumulator width are decoded incorrectly.

Usage: apply_routine_overrides.py <routines.txt> <overrides.txt>
"""
import sys


def parse_entries(path):
    return [ln for ln in open(path).read().splitlines()]


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 1
    list_path, overrides_path = sys.argv[1], sys.argv[2]
    lines = parse_entries(list_path)

    overrides = []
    for ln in open(overrides_path).read().splitlines():
        tok = ln.split("#", 1)[0].split()
        if not tok:
            continue
        if len(tok) != 3 or tok[2].upper() not in ("JSR", "JSL"):
            raise SystemExit(f"bad override line: {ln!r}")
        addr = tok[0].upper()
        int(addr, 16)
        overrides.append((addr, f"{addr} {int(tok[1], 16):02X} {tok[2].upper()}"))

    by_addr = {addr: line for addr, line in overrides}
    replaced = 0
    kept = []
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if tok and tok[0].upper() in by_addr:
            kept.append(by_addr[tok[0].upper()])
            replaced += 1
        else:
            kept.append(ln)

    present = {ln.split("#", 1)[0].split()[0].upper()
               for ln in kept if ln.split("#", 1)[0].split()}
    added = 0
    for addr, line in overrides:
        if addr not in present:
            kept.append(line)
            present.add(addr)
            added += 1

    open(list_path, "w").write("\n".join(kept) + "\n")
    print(f"apply_routine_overrides: {replaced} replaced, {added} appended "
          f"({len(present)} total)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
