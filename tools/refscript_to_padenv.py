#!/usr/bin/env python3
"""Convert a Shadowrun refrun input script to SNESRECOMP_PAD_SCRIPT syntax.

refrun semantics: state changes at `<frame> BUTTON...` and persists until changed;
`-` clears. snesrecomp prefers explicit frame ranges and counts presented frames
from 1, so we add an offset of 1 by default.
"""
import argparse

NAMES = ["B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("script")
    ap.add_argument("--frame-offset", type=int, default=1)
    args = ap.parse_args()

    events = []
    for raw in open(args.script):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        tok = line.split()
        frame = int(tok[0])
        mask = 0
        for name in tok[1:]:
            if name == "-":
                continue
            mask |= 1 << NAMES.index(name.upper())
        events.append((frame + args.frame_offset, mask))
    events.sort()

    parts = []
    for i, (frame, mask) in enumerate(events):
        if mask == 0:
            continue
        end = events[i + 1][0] - 1 if i + 1 < len(events) else frame + 3
        if end < frame:
            continue
        buttons = "+".join(NAMES[b] for b in range(12) if mask & (1 << b))
        if frame == end:
            parts.append(f"{frame}:{buttons}")
        else:
            parts.append(f"{frame}-{end}:{buttons}")
    print(" ".join(parts))


if __name__ == "__main__":
    main()
