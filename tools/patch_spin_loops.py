#!/usr/bin/env python3
"""Inject recomp_timed_yield() into interrupt-wait spin loops in autogen output.

Autogen emits native loops waiting on RAM flags updated by NMI/IRQ handlers. Since a
native body does not return to the CPU interpreter, these loops deadlock unless they
explicitly yield pending interrupts. This pass finds those loops and rewrites the
back-branch to call recomp_timed_yield() first.
"""
import argparse
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen_snesrecomp_regs as regs


def patch_function(body):
    lines = body.splitlines(keepends=True)
    patched = 0
    for i, line in enumerate(lines):
        m = re.match(r"(\s*)(L_[0-9A-F]{4}):;", line)
        if not m:
            continue
        label = m.group(2)
        chunk = []
        end = None
        for j in range(i + 1, len(lines)):
            chunk.append(lines[j])
            if re.search(r"\bgoto\s+" + label + r";", lines[j]):
                end = j
                break
        if end is None:
            continue
        text = "".join(chunk)
        if regs.WRITE_RE.search(text):
            continue
        has_ram_read = ("0x7E" in text or "0x7F" in text or "g_dp(" in text or
                        "g_dpx(" in text or "g_dpy(" in text or "g_sr(" in text or
                        "g_abs(0x0" in text or "g_abs(0x1" in text)
        if not has_ram_read:
            continue
        line_j = lines[end]
        if "recomp_timed_yield" in line_j:
            continue
        new_line = re.sub(r"if \(([^()]+)\) goto (L_[0-9A-F]{4});",
                          r"if (\1) { recomp_timed_yield(); goto \2; }", line_j, count=1)
        if new_line == line_j:
            new_line = re.sub(r"\bgoto (L_[0-9A-F]{4});",
                              r"recomp_timed_yield(); goto \1;", line_j, count=1)
        if new_line != line_j:
            lines[end] = new_line
            patched += 1
    return "".join(lines), patched


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    text = open(args.inp).read()
    parts = re.split(r"(void gen_[0-9A-Fa-f]{6}\s*\(void\)\s*\{)", text)
    out = []
    total = 0
    funcs = 0
    for idx, part in enumerate(parts):
        if idx % 2 == 1:
            out.append(part)
            continue
        if part.startswith("\n}") or "\n}\n" not in part:
            out.append(part)
            continue
        body, sep, rest = part.partition("\n}\n")
        new_body, n = patch_function(body)
        out.append(new_body + sep + rest)
        total += n
        if n:
            funcs += 1
    open(args.out, "w").write("".join(out))
    print(f"patch_spin_loops: injected yield in {funcs} functions ({total} loops)")


if __name__ == "__main__":
    main()
