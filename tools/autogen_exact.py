#!/usr/bin/env python3
"""Wrap snesrecomp's autogen.py with exact per-instruction cycle totals.

The stock lifter estimates each instruction's cost from its size and a handful
of access assumptions. That badly undercharges stack operations, calls/returns,
branches, and (especially) MVN/MVP, which the CPU re-executes once per byte.
This wrapper keeps the stock semantics generator and replaces only its
``cycles()`` callback, returning C expressions that ask the runtime for the
same access-time rules LakeSnes applies. recomp_tick() then advances the clock
by the genuine total for each translated instruction.
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "third_party", "snesrecomp", "tools"))
import autogen as ag  # noqa: E402

STOCK_CYCLES = ag.cycles
# "access" (default): charge fetch/idle only in recomp_tick(), and let the
# gen_ops memory/stack helpers advance the clock at each actual data access.
# "total": charge every cycle up front in recomp_tick() (no access helpers).
ACCESS_ORDERED = os.environ.get("SR_TIMING_MODE", "access") == "access"

A_READ = {"LDA", "AND", "ORA", "EOR", "ADC", "SBC", "CMP", "BIT"}
A_WRITE = {"STA", "STZ"}
X_READ = {"LDX", "CPX"}
X_WRITE = {"STX"}
Y_READ = {"LDY", "CPY"}
Y_WRITE = {"STY"}
RMW = {"INC", "DEC", "ASL", "LSR", "ROL", "ROR", "TSB", "TRB"}
DATA_MODES = {"dp", "dpx", "dpy", "abs", "absx", "absy", "long", "longx",
              "dpi", "dpiy", "dpxi", "dpil", "dpily", "sr", "sriy"}
BRANCH_COND = {
    "BEQ": "g_cpu.flag_Z", "BNE": "!g_cpu.flag_Z",
    "BCS": "g_cpu.flag_C", "BCC": "!g_cpu.flag_C",
    "BMI": "g_cpu.flag_N", "BPL": "!g_cpu.flag_N",
    "BVS": "g_cpu.flag_V", "BVC": "!g_cpu.flag_V",
}


def fetch(ins, bank):
    return f"recomp_code_cycles(0x{bank & 0xFF:02X}u, 0x{ins['pc']:04X}u, {ins['total']}u)"


def data(ea, n):
    return f"recomp_data_cycles({ea}, {n})"


def stack(n, push):
    return f"recomp_stack_cycles(g_cpu.S, {n}, {'true' if push else 'false'})"


def dp_idle():
    return "((g_cpu.DP & 0xFFu) ? 6 : 0)"


def sum_expr(parts):
    parts = [p for p in parts if p]
    return " + ".join(parts) if parts else "0"


def addr_info(ins, is_write):
    """Return (data EA expression, pointer-read cycle expression, idle cycles)."""
    mode, v = ins["mode"], ins["val"]
    if mode == "dp":
        return f"g_dp(0x{v:02X})", "", dp_idle()
    if mode == "dpx":
        return f"g_dpx(0x{v:02X})", "", "6 + " + dp_idle()
    if mode == "dpy":
        return f"g_dpy(0x{v:02X})", "", "6 + " + dp_idle()
    if mode == "dpi":
        ptr = f"g_dp(0x{v:02X})"
        return f"(G_DB | recomp_peek16({ptr}))", data(ptr, 2), dp_idle()
    if mode == "dpiy":
        ptr = f"g_dp(0x{v:02X})"
        p = f"recomp_peek16({ptr})"
        ea = f"((G_DB | {p}) + g_cpu.Y) & 0xFFFFFFu"
        page = "6" if is_write else f"((!g_cpu.flag_X || (({p} >> 8) != (({p} + g_cpu.Y) >> 8))) ? 6 : 0)"
        return ea, data(ptr, 2), dp_idle() + " + " + page
    if mode == "dpxi":
        ptr = f"g_dpx(0x{v:02X})"
        return f"(G_DB | recomp_peek16({ptr}))", data(ptr, 2), "6 + " + dp_idle()
    if mode == "dpil":
        ptr = f"g_dp(0x{v:02X})"
        return f"recomp_peek24({ptr})", data(ptr, 3), dp_idle()
    if mode == "dpily":
        ptr = f"g_dp(0x{v:02X})"
        return f"(recomp_peek24({ptr}) + g_cpu.Y) & 0xFFFFFFu", data(ptr, 3), dp_idle()
    if mode == "sr":
        return f"g_sr(0x{v:02X})", "", "6"
    if mode == "sriy":
        ptr = f"g_sr(0x{v:02X})"
        p = f"recomp_peek16({ptr})"
        return f"((G_DB | {p}) + g_cpu.Y) & 0xFFFFFFu", data(ptr, 2), "12"
    if mode == "abs":
        return f"g_abs(0x{v:04X})", "", ""
    if mode in ("absx", "absy"):
        reg = "X" if mode == "absx" else "Y"
        ea = f"g_abs{reg.lower()}(0x{v:04X})"
        if is_write:
            idle = "6"
        else:
            idle = (f"((!g_cpu.flag_X || ((0x{v:04X}u >> 8) != "
                    f"((0x{v:04X}u + g_cpu.{reg}) >> 8))) ? 6 : 0)")
        return ea, "", idle
    if mode == "long":
        return f"0x{v:06X}u", "", ""
    if mode == "longx":
        return f"g_longx(0x{v:06X}u)", "", ""
    return None


def cycles_exact(ins, bank):
    n, mode = ins["name"], ins["mode"]
    f = fetch(ins, bank)
    wm = 1 if ins["m8"] else 2
    wx = 1 if ins["x8"] else 2

    # Returns and calls include their stack traffic and internal idles.
    if n == "RTS":
        return sum_expr([f, "18", stack(2, False)])
    if n == "RTL":
        return sum_expr([f, "12", stack(3, False)])
    if n == "RTI":
        return sum_expr([f, "12", stack(4, False)])
    if n == "JSR":
        if mode == "abxi":
            if ACCESS_ORDERED:
                return sum_expr([f, "6"])
            ea = f"(0x{(bank & 0xFF):02X}0000u | (uint16_t)(0x{ins['val']:04X} + g_cpu.X))"
            return sum_expr([f, "6", data(ea, 2), stack(2, True)])
        return sum_expr([f, "6"] if ACCESS_ORDERED else [f, "6", stack(2, True)])
    if n == "JSL":
        if ACCESS_ORDERED:
            return "0"  # g_jsl body emits fetch/push/K/idle/newK/push timing
        return sum_expr([f, "6", stack(3, True)])
    if n == "PEA":
        return sum_expr([f] if ACCESS_ORDERED else [f, stack(2, True)])
    if n == "PEI":
        return sum_expr([f, dp_idle()] if ACCESS_ORDERED else
                        [f, dp_idle(), data(f"g_dp(0x{ins['val']:02X})", 2), stack(2, True)])
    if n == "PER":
        return sum_expr([f, "6"] if ACCESS_ORDERED else [f, "6", stack(2, True)])

    # Jumps: indirect forms read their pointer table; direct forms just fetch.
    if n == "JMP":
        if mode == "abs":
            return f
        if mode == "ind":
            return sum_expr([f] if ACCESS_ORDERED else [f, data(f"0x{ins['val']:04X}u", 2)])
        if mode == "abxi":
            ea = f"(0x{(bank & 0xFF):02X}0000u | (uint16_t)(0x{ins['val']:04X} + g_cpu.X))"
            return sum_expr([f, "6"] if ACCESS_ORDERED else [f, "6", data(ea, 2)])
        return STOCK_CYCLES(ins, bank)
    if n == "JML":
        if mode == "long":
            return f
        if mode == "indl":
            return sum_expr([f] if ACCESS_ORDERED else [f, data(f"0x{ins['val']:04X}u", 3)])
        return STOCK_CYCLES(ins, bank)

    if n in ("MVN", "MVP"):
        if ACCESS_ORDERED:
            # g_mvn/g_mvp perform the per-byte fetch/idle/access timing and
            # boundary suspension themselves; tick 0 just records the PC and
            # checks the entry boundary.
            return "0"
        dst, src = ins["val"] & 0xFF, (ins["val"] >> 8) & 0xFF
        step = 1 if n == "MVN" else -1
        return (f"recomp_block_move_cycles(0x{dst:02X}u, 0x{src:02X}u, "
                f"g_cpu.X, g_cpu.Y, g_cpu.C, g_cpu.flag_X, {step}, {f})")

    # Branches charge one extra internal cycle only when taken.
    if n in BRANCH_COND:
        return sum_expr([f, f"({BRANCH_COND[n]} ? 6 : 0)"])
    if n == "BRA":
        return sum_expr([f, "6"])
    if n == "BRL":
        return sum_expr([f, "6"])

    # Stack pushes/pulls.
    push_width = {"PHA": wm, "PHX": wx, "PHY": wx, "PHD": 2, "PHB": 1, "PHK": 1, "PHP": 1}
    pull_width = {"PLA": wm, "PLX": wx, "PLY": wx, "PLD": 2, "PLB": 1, "PLP": 1}
    if n in push_width:
        return sum_expr([f, "6"] if ACCESS_ORDERED else [f, "6", stack(push_width[n], True)])
    if n in pull_width:
        return sum_expr([f, "12"] if ACCESS_ORDERED else [f, "12", stack(pull_width[n], False)])

    if n in ("REP", "SEP"):
        return sum_expr([f, "6"])
    if n == "XBA":
        return sum_expr([f, "12"])   # two internal cycles

    # Normal memory operations: fetch + addressing idles + data/stack traffic.
    if mode in DATA_MODES:
        is_write = n in A_WRITE or n in X_WRITE or n in Y_WRITE
        info = addr_info(ins, is_write)
        if info is None:
            return STOCK_CYCLES(ins, bank)
        ea, ptrcyc, idle = info
        width = wm if (n in A_READ or n in A_WRITE or n in RMW) else wx
        datacyc = ""
        if n in RMW:
            datacyc = f"2 * {data(ea, width)}"       # read + write + one idle
            idle = sum_expr([idle, "6"])
        elif n in A_READ or n in A_WRITE or n in X_READ or n in X_WRITE or n in Y_READ or n in Y_WRITE:
            datacyc = data(ea, width)
        if ACCESS_ORDERED:
            return sum_expr([f, idle])
        return sum_expr([f, ptrcyc, datacyc, idle])

    # Implied/accumulator and immediate forms: two cycles (fetch + one idle),
    # except immediates which have no extra idle.
    if mode in ("imp", "imm8"):
        if mode == "imm8":
            return f
        return sum_expr([f, "6"])
    if mode in ("immA", "immX"):
        return f

    # Unknown/unsupported: retain the stock estimate so generation still works.
    return STOCK_CYCLES(ins, bank)


def rewrite_tick_at(path):
    """Emit the architectural instruction PC with each tick so native bodies can
    be suspended/resumed at vblank or frame boundaries."""
    try:
        import re
        _lines = open(path).read().splitlines()
        _bank = 0
        for _i, _line in enumerate(_lines):
            _m = re.match(r"/\* \$([0-9A-F]{6}),", _line)
            if _m:
                _bank = int(_m.group(1), 16) >> 16
                continue
            _m = re.match(r"^(\s*)recomp_tick\(", _line)
            if not _m:
                continue
            _cm = re.search(r"/\* ([0-9A-F]{4}) [A-Z]{3} \*/", _line)
            if _cm:
                _pc = int(_cm.group(1), 16)
                _lines[_i] = _line.replace("recomp_tick(",
                                           f"recomp_tick_at(0x{_bank:02X}{_pc:04X}u, ", 1)
        open(path, "w").write("\n".join(_lines) + "\n")
    except Exception as _e:
        print(f"autogen_exact: tick-at rewrite skipped: {_e}", file=sys.stderr)


if __name__ == "__main__":
    ag.cycles = cycles_exact
    ag.main()
    _out_path = sys.argv[3] if len(sys.argv) > 3 else None
    if _out_path:
        rewrite_tick_at(_out_path)
        import stackless_codegen
        _text, _contexts = stackless_codegen.transform_game_file(_out_path)
        open(_out_path, "w").write(_text)
        print(f"stackless_codegen: {len(_contexts)} game contexts")

