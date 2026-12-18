#!/usr/bin/env python3
"""Give the glove-action Talk entry the same R-button shortcut as doors.

The action-menu builder stores each row's hotkey at $1F9E; Talk (accepted
action bit $0002) is built with hotkey 0, while Pick Up / Open / Close use
$0010 (the SNES R shoulder button).  The direct glove-action path masks the
accepted actions with $0610 before dispatching R, excluding Talk.

These small single-purpose rewrites make both sites call runtime helpers in
tools/shadowrun_native.c.  The helpers are live-only so scripted/headless
parity remains byte-identical to the original game.
"""
import sys
from pathlib import Path

PROTO = """
/* ACTION_TALK_R_PATCHED */
extern uint16_t sr_action_talk_r_hotkey(void);
extern uint16_t sr_action_r_actions_mask(void);
"""


def sub_line(lines, marker, old, new):
    hit = False
    for i, line in enumerate(lines):
        if marker in line and old in line:
            lines[i] = line.replace(old, new)
            hit = True
    if not hit:
        raise SystemExit(f"patch_action_hotkeys: missing {marker} / {old}")


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: patch_action_hotkeys.py game_gen_native.c")
    path = Path(sys.argv[1])
    text = path.read_text()
    if "ACTION_TALK_R_PATCHED" in text:
        return
    lines = text.splitlines(keepends=True)

    for i, line in enumerate(lines):
        if line.startswith("#include <snesrecomp/gen_ops.h>"):
            lines.insert(i + 1, PROTO)
            break
    else:
        raise SystemExit("patch_action_hotkeys: include block not found")

    # Action-menu row building: Talk row hotkey $0000 -> runtime R hotkey.
    # Marker 99CF is the LDA #$0000 immediately before STA $1F9E,Y.
    sub_line(lines, "/* 99CF LDA */",
             "uint16_t _v = 0x0000;",
             "uint16_t _v = sr_action_talk_r_hotkey();")

    # Direct glove R-button action mask: $0610 -> runtime mask (includes Talk).
    sub_line(lines, "/* C011 AND */",
             "g_cpu.C & 0x0610",
             "g_cpu.C & sr_action_r_actions_mask()")

    path.write_text("".join(lines))


if __name__ == "__main__":
    main()
