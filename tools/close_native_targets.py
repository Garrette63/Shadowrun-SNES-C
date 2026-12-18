#!/usr/bin/env python3
"""Append direct native call targets found in generated C to a routine list.

This closes the static call graph for routines lifted by autogen so command
handlers and helpers reached from unprofiled scripts still have native callees.

Usage: close_native_targets.py <routines.txt> <gen.c> [more.c ...]
"""
import re
import sys


CALL_RE = re.compile(
    r"func_table_call(?:_jsr)?\(\s*(?:0x[0-9A-Fa-f]+u?\s*\|\s*)?"
    r"(?:0x)?([0-9A-Fa-f]{6})u?\s*\)"
)


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    list_path = sys.argv[1]
    lines = open(list_path).read().splitlines()
    have = set()
    for ln in lines:
        tok = ln.split("#", 1)[0].split()
        if tok:
            have.add(tok[0].upper())
    added = 0
    for path in sys.argv[2:]:
        text = open(path).read()
        for m in CALL_RE.finditer(text):
            addr = m.group(1).upper()
            if addr == "800000":
                continue
            if addr not in have:
                lines.append(f"{addr} 00 JSR")
                have.add(addr)
                added += 1
    open(list_path, "w").write("\n".join(lines) + "\n")
    print(f"close_native_targets: appended {added} direct targets ({len(have)} total)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
