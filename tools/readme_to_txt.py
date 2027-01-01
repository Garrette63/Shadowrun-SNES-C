#!/usr/bin/env python3
"""Convert the repository README.md into the plain-text README.txt shipped in
release packages, with a release-version banner."""

import re
import sys


def convert_line(line, in_code):
    if line.startswith("```"):
        return "", not in_code
    if in_code:
        return "    " + line, in_code
    stripped = line.strip()
    if stripped.startswith("|") and stripped.endswith("|"):
        cells = [c.strip() for c in stripped.strip("|").split("|")]
        if all(re.fullmatch(r":?-+:?", c) for c in cells if c):
            return "", in_code
        line = re.sub(r"^\s*\|", "", line)
        line = re.sub(r"\|\s*$", "", line)
        line = line.replace("|", "  ")
    line = re.sub(r"!\[([^\]]*)\]\([^)]+\)", r"[image: \1]", line)
    line = re.sub(r"\[([^\]]+)\]\(([^)]+)\)", r"\1 (\2)", line)
    line = line.replace("**", "").replace("__", "")
    line = line.replace("`", "")
    line = re.sub(r"^\s*#{1,6}\s+", "", line)
    return line.rstrip(), in_code


def main(argv):
    if len(argv) != 4:
        raise SystemExit(f"usage: {argv[0]} VERSION README.md README.txt")
    version, src, dst = argv[1], argv[2], argv[3]
    lines = open(src, encoding="utf-8").read().splitlines()
    out = [f"Shadowrun (USA) SNES - Native Port {version}",
           "=" * (len(f"Shadowrun (USA) SNES - Native Port {version}")), ""]
    in_code = False
    for raw in lines:
        line, in_code = convert_line(raw, in_code)
        if line:
            out.append(line)
        elif not in_code:
            out.append("")
    # Collapse excess blank lines while keeping paragraphs readable.
    collapsed = []
    for line in out:
        if not line and collapsed and not collapsed[-1]:
            continue
        collapsed.append(line)
    open(dst, "w", encoding="utf-8", newline="\n").write(
        "\n".join(collapsed).rstrip() + "\n")


if __name__ == "__main__":
    main(sys.argv)
