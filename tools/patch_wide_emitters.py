#!/usr/bin/env python3
"""Patch generated native actor sprite emitters for optional Wide View.

The original game emits OAM sprite coordinates for the native 256x224 window
and culls at 248/216 bounds.  Wide View adds up to 48 px on each side and uses
the full 9-bit OAM X coordinate as the logical viewport X.  These small,
single-purpose rewrites make the emitter bounds and X writes runtime-aware
through helpers in tools/shadowrun_native.c; native-width behavior is unchanged.
"""
import sys
from pathlib import Path

PROTO = """
/* WIDE_OAM_PATCHED */
extern bool sr_wide_enabled(void);
extern bool snesrecomp_wide_transition_skip(void);
extern uint16_t sr_wide_x_cull_limit(void);
extern uint16_t sr_wide_x_neg_limit(void);
extern bool sr_wide_x_neg_ok(uint16_t x);
extern void sr_wide_oam_store_x(uint32_t byte_addr, uint16_t native_x);
extern void sr_wide_oam_store_x_dp(uint32_t byte_addr, uint16_t dp_addr);
"""

def sub_line(lines, marker, old, new, required=True):
    hit = False
    for i, line in enumerate(lines):
        if marker in line and old in line:
            lines[i] = line.replace(old, new)
            hit = True
    if required and not hit:
        raise SystemExit(f"patch_wide_emitters: missing {marker} / {old}")

def main():
    if len(sys.argv) != 2:
        raise SystemExit("usage: patch_wide_emitters.py game_gen_native.c")
    path = Path(sys.argv[1])
    text = path.read_text()
    if "WIDE_OAM_PATCHED" in text:
        return
    lines = text.splitlines(keepends=True)

    # Prototypes after the generated includes.
    for i, line in enumerate(lines):
        if line.startswith("#include <snesrecomp/gen_ops.h>"):
            lines.insert(i + 1, PROTO)
            break
    else:
        raise SystemExit("patch_wide_emitters: include block not found")

    # B2BE: right-edge test for a projected actor's left side; shift its
    # threshold by the 48px wide margin so partially-visible left-edge actors
    # are not hidden at $80B266 before their tiles reach the OAM emitters.
    sub_line(lines, "/* B2BE ADC */",
             "g_adc16(g_cpu.C, 0x0008)",
             "g_adc16(g_cpu.C, sr_wide_enabled() ? 0x0038u : 0x0008u)")

    # Transition accelerator: while the PPU is fading or forced-blank, skip
    # alternating waits in the central $81EE7C frame-wait helper. This halves
    # fade/black loading time only in Wide View; native timing is untouched.
    needle = "static void gen_81EE7C_body(uint32_t entry_pc) {\n"
    repl = needle + (
        "    if (entry_pc == 0x81EE7Cu && snesrecomp_wide_transition_skip()) return;\n")
    for i, line in enumerate(lines):
        if line == needle:
            lines[i] = repl
            break
    else:
        raise SystemExit("patch_wide_emitters: gen_81EE7C_body not found")

    # Target scan stays in its native coordinate space for reliable target
    # selection/interaction; only the cursor sprite uses wide OAM X.

    # B101 single-sprite emitter: allow [-64, -1], widen upper X bound to 304.
    sub_line(lines, "/* B122 BMI */",
             "if (g_cpu.flag_N) goto L_B15A;",
             "if (g_cpu.flag_N && !sr_wide_x_neg_ok(g_cpu.C)) goto L_B15A;")
    sub_line(lines, "/* B124 CMP */",
             "{ g_cmp16(g_cpu.C, 0x00F8); }",
             "{ if (g_cpu.flag_N && sr_wide_x_neg_ok(g_cpu.C)) g_cpu.flag_C = false; "
             "else g_cmp16(g_cpu.C, sr_wide_x_cull_limit()); }")
    sub_line(lines, "/* B12B STA */",
             "g_wr8(_e, (uint8_t)(uint8_t)g_cpu.C);",
             "sr_wide_oam_store_x(_e, (uint16_t)g_cpu.C);")

    # B273 actor-loop X bound.
    sub_line(lines, "/* B27C CMP */",
             "{ g_cmp16(g_cpu.C, 0x00F8); }",
             "{ g_cmp16(g_cpu.C, sr_wide_x_cull_limit()); }")

    # B726 multi-tile emitter bounds and X write.
    sub_line(lines, "/* B738 CMP */",
             "{ g_cmp16(g_cpu.C, 0xFFF8); }",
             "{ g_cmp16(g_cpu.C, sr_wide_x_neg_limit()); }")
    sub_line(lines, "/* B73D CMP */",
             "{ g_cmp16(g_cpu.C, 0x00F8); }",
             "{ g_cmp16(g_cpu.C, sr_wide_x_cull_limit()); }")
    sub_line(lines, "/* B768 STA */",
             "g_wr8(_e, (uint8_t)(uint8_t)g_cpu.C);",
             "sr_wide_oam_store_x_dp(_e, (uint16_t)g_dp(0x11));")

    # B7A3 ORA applies the legacy negative-X high-table bit when $12 bit7 is
    # set.  The wide OAM helper already encodes X msb, so in Wide View load the
    # existing high-table byte instead (the following STA then stores it
    # unchanged); native width keeps the original OR.
    sub_line(lines, "/* B7A3 ORA */",
             "uint8_t _v = (uint8_t)((uint8_t)g_cpu.C | g_rd8(_e));",
             "uint8_t _v = sr_wide_enabled() ? g_rd8(_e) "
             ": (uint8_t)((uint8_t)g_cpu.C | g_rd8(_e));")

    path.write_text("".join(lines))

if __name__ == "__main__":
    main()
