#!/usr/bin/env python3
"""Give the glove/item-action Talk, Give and Use entries R-button prompts/actions.

The action-menu builder stores each row's hotkey at $1F9E; Talk, Give and Use
are built with hotkey 0, while Pick Up / Open / Close use $0010 (SNES R).
Direct R on an NPC must also enter the game's Talk dialog branch.  The prompt
is baked into the menu text, so the decoded Talk/Give/Use text gets the same
R glyph bytes as Open/Close.

Runtime helpers in tools/shadowrun_native.c keep scripted/headless parity on
the original values.  This script is idempotent and is run by phase9_native.sh.
"""
import sys
from pathlib import Path

MARKER = "ACTION_ITEM_R_PATCHED_V3"
PROTOS = [
    "extern uint16_t sr_action_talk_r_hotkey(void);",
    "extern uint16_t sr_action_give_r_hotkey(void);",
    "extern uint16_t sr_action_use_r_hotkey(void);",
    "extern uint16_t sr_action_r_actions_mask(void);",
    "extern bool sr_action_use_talk_branch(uint16_t accepted);",
    "extern void sr_action_menu_text_hook(void);",
]


def ensure_protos(lines):
    for i, line in enumerate(lines):
        if line.startswith("#include <snesrecomp/gen_ops.h>"):
            for j, old in enumerate(lines):
                if "ACTION_TALK_R_PATCHED_V2" in old or MARKER in old:
                    lines[j] = f"\n/* {MARKER} */\n"
                    break
            else:
                lines.insert(i + 1, f"\n/* {MARKER} */\n")
            missing = [p for p in PROTOS if not any(p in x for x in lines)]
            if missing:
                lines[i + 1:i + 1] = [p + "\n" for p in missing]
            return
    raise SystemExit("patch_action_hotkeys: include block not found")


def patch_line(lines, marker, old, new, already=None):
    for i, line in enumerate(lines):
        if marker not in line:
            continue
        if already and already in line:
            return
        if old not in line:
            raise SystemExit(f"patch_action_hotkeys: missing {marker} / {old}")
        lines[i] = line.replace(old, new)
        return
    raise SystemExit(f"patch_action_hotkeys: missing {marker}")


def insert_after_line(lines, marker, text):
    for i, line in enumerate(lines):
        if marker in line:
            if text.strip() in line or (i + 1 < len(lines) and text in lines[i + 1]):
                return
            lines.insert(i + 1, text)
            return
    raise SystemExit(f"patch_action_hotkeys: missing {marker}")


def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: patch_action_hotkeys.py game_gen_native.c")
    path = Path(sys.argv[1])
    text = path.read_text()
    if MARKER in text:
        return
    lines = text.splitlines(keepends=True)
    ensure_protos(lines)

    # Action-menu row building: Talk hotkey $0000 -> live R hotkey ($0010).
    patch_line(lines, "/* 99CF LDA */",
               "uint16_t _v = 0x0000;",
               "uint16_t _v = sr_action_talk_r_hotkey();",
               already="sr_action_talk_r_hotkey")

    # Action-menu row building: Give hotkey $0000 -> live R hotkey ($0010).
    patch_line(lines, "/* 9A05 LDA */",
               "uint16_t _v = 0x0000;",
               "uint16_t _v = sr_action_give_r_hotkey();",
               already="sr_action_give_r_hotkey")

    # Action-menu row building: Use hotkey $0000 -> live R hotkey ($0010).
    patch_line(lines, "/* 9A20 LDA */",
               "uint16_t _v = 0x0000;",
               "uint16_t _v = sr_action_use_r_hotkey();",
               already="sr_action_use_r_hotkey")

    # Direct R glove action mask: include Talk ($0002) live.
    patch_line(lines, "/* C011 AND */",
               "g_cpu.C & 0x0610",
               "g_cpu.C & sr_action_r_actions_mask()",
               already="sr_action_r_actions_mask")

    # Direct R on a talkable target: take the same branch as menu-selected Talk.
    patch_line(lines, "/* C010 TXA */",
               "g_nz16(_v); }",
               "g_nz16(_v); } if (sr_action_use_talk_branch(g_cpu.C)) goto L_BFF1;",
               already="sr_action_use_talk_branch")

    # Text decoding tail: append the R prompt glyph sequence for exact "Talk".
    insert_after_line(lines, "/* FE81 STZ */",
                      "    sr_action_menu_text_hook();\n")

    path.write_text("".join(lines))


if __name__ == "__main__":
    main()
