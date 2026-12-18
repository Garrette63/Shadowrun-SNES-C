#!/usr/bin/env python3
"""Rewrite lifted native C into resumable, version-portable routines.

Every lifted routine becomes a *body* function taking an architectural entry PC
and a context wrapper that sets the current routine context. Instruction lines
get resume labels and a switch so execution can continue at any instruction PC
after a frame-boundary suspension or a save/load.

Native calls stay as ordinary C calls for speed, but are wrapped with symbolic
continuation frames (`recomp_native_frame_push/pop`) recording the caller
context, continuation PC, and caller stack-pop size. A suspension or context
switch can therefore be represented without any host C stack/ucontext data.
"""
import re
import sys

TICK_RE = re.compile(r"recomp_tick_at\(0x([0-9A-Fa-f]{6})u")
OP_RE = re.compile(r"/\*.*?([0-9A-Fa-f]{4,6})\s+([A-Z]{3})\s*\*/")
CALL_RE = re.compile(r"func_table_call(?:_jsr)?\(")


def find_matching(text, open_idx):
    depth = 0
    for i in range(open_idx, len(text)):
        if text[i] == "(":
            depth += 1
        elif text[i] == ")":
            depth -= 1
            if depth == 0:
                return i
    raise ValueError("unbalanced call expression")


def insert_call_frames(line, fn_entry, pc=None):
    """Insert push/pop around call expressions that have a return continuation.

    Returns (new_line, list_of_(cont_pc, pop_bytes)).
    """
    inserted = []
    out = line
    search = 0
    while True:
        m = CALL_RE.search(out, search)
        if not m:
            break
        open_idx = out.find("(", m.start())
        close_idx = find_matching(out, open_idx)
        after = close_idx + 1
        semi = after
        while semi < len(out) and out[semi] in " \t":
            semi += 1
        if semi >= len(out) or out[semi] != ";":
            raise ValueError(f"call without semicolon: {line!r}")
        rest = out[after:]
        tail_transfer = bool(re.match(r"\s*return\s*;", rest))
        opm = OP_RE.search(out)
        op = opm.group(2) if opm else ""
        if tail_transfer and op in ("JMP", "JML"):
            search = semi + 1
            continue

        if pc is None:
            pc_match = TICK_RE.search(out)
            if not pc_match:
                raise ValueError(f"call line without instruction PC: {line!r}")
            pc = int(pc_match.group(1), 16)
        if op == "JSR":
            cont_pc = pc + 3
            pop_bytes = 2
        elif op == "JSL":
            cont_pc = pc + 4
            pop_bytes = 3
        elif op == "RTS":
            gm = re.search(r"goto L_([0-9A-Fa-f]{4,6});", out[after:])
            if not gm:
                raise ValueError(f"dynamic RTS call without goto: {line!r}")
            cont_pc = (pc & 0xFF0000) | (int(gm.group(1), 16) & 0xFFFF)
            sm = re.search(r"g_cpu\.S \+= (\d+);", out[after:])
            if not sm:
                raise ValueError(f"dynamic RTS call without post pop: {line!r}")
            pop_bytes = int(sm.group(1))
        else:
            sm = re.search(r"g_cpu\.S \+= (\d+);", out[after:])
            if not sm:
                search = semi + 1
                continue
            pop_bytes = int(sm.group(1))
            cont_pc = pc + (4 if pop_bytes == 3 else 3)

        push = f"recomp_native_frame_push(0x{cont_pc:06X}u, {pop_bytes}u); "
        pop = " recomp_native_frame_pop();"
        out = (out[:m.start()] + push + out[m.start():semi + 1] +
               pop + out[semi + 1:])
        inserted.append((cont_pc, pop_bytes))
        search = semi + 1 + len(push) + len(pop)
    return out, inserted


def parse_instruction_lines(body):
    entries = []
    for line in body:
        ticks = TICK_RE.findall(line)
        entries.append({"line": line, "ticks": [int(t, 16) for t in ticks]})
    return entries


def transform_routine(name, entry_addr, body_lines, wrapper_name=None,
                      register=True, call_hook=None, entries_override=None,
                      prefix_cases=None, ctx_expr=None):
    """Transform a generated routine body into a resumable body + wrapper."""
    body_name = f"{name}_body"
    entries = entries_override or parse_instruction_lines(body_lines)
    resume_cases = []
    seq = 0
    for ent in entries:
        line = ent["line"]
        if not ent["ticks"]:
            continue
        if len(ent["ticks"]) > 1:
            raise ValueError(f"multi-tick line in {name}: {line!r}")
        pc = ent["ticks"][0]
        label = f"RS_{name}_{seq:04d}"
        seq += 1
        new_line = line.replace("recomp_tick_at(", "SR_NATIVE_TICK(", 1)
        if call_hook is not None:
            new_line = call_hook(name, entry_addr, pc, new_line)
        elif "func_table_call" in new_line:
            new_line, _ = insert_call_frames(new_line, entry_addr, pc)
        ent["line"] = f"    {label}:;\n" + new_line
        resume_cases.append((pc, label))

    out = [f"static void {body_name}(uint32_t entry_pc) {{\n",
           "    switch (entry_pc) {\n"]
    seen_pc = set()
    for pc, label in (prefix_cases or []) + resume_cases:
        if pc in seen_pc:
            continue
        seen_pc.add(pc)
        out.append(f"    case 0x{pc:06X}u: goto {label};\n")
    out.append("    default: recomp_native_bad_pc(entry_pc); return;\n")
    out.append("    }\n")
    for ent in entries:
        out.append(ent["line"])
    out.append("}\n")
    if wrapper_name or register:
        wrap = wrapper_name or name
        ce = ctx_expr if ctx_expr else f"0x{entry_addr:06X}u"
        entry_lit = f"0x{entry_addr:06X}u"
        out.append(f"void {wrap}(void) {{\n")
        out.append(f"    uint32_t _prev_ctx = recomp_native_enter_ctx({ce});\n")
        out.append(f"    {body_name}({entry_lit});\n")
        out.append("    recomp_native_leave_ctx(_prev_ctx);\n")
        out.append("}\n")
    return out, entry_addr, body_name


def transform_game_file(path):
    lines = open(path).read().splitlines(keepends=True)
    out = []
    i = 0
    contexts = []
    while i < len(lines):
        line = lines[i]
        m = re.match(r"void gen_([0-9A-F]{6})\(void\) \{\n?$", line)
        if not m:
            out.append(line)
            i += 1
            continue
        name = f"gen_{m.group(1)}"
        entry = None
        for back in range(max(0, len(out) - 3), len(out)):
            cm = re.search(r"/\* \$([0-9A-F]{6}), entered with P=", out[back])
            if cm:
                entry = int(cm.group(1), 16)
                break
        if entry is None:
            entry = 0x800000 | int(m.group(1), 16)
        j = i + 1
        body = []
        while j < len(lines) and lines[j] not in ("}\n", "}"):
            body.append(lines[j])
            j += 1
        if j >= len(lines):
            raise ValueError(f"unterminated function {name}")
        new_lines, ctx, body_name = transform_routine(name, entry, body)
        out.extend(new_lines)
        contexts.append((ctx, body_name))
        i = j + 1

    reg = ["\nvoid gen_resume_register_all(void) {\n"]
    for ctx, body_name in contexts:
        reg.append(f"    recomp_native_register_context(0x{ctx:08X}u, {body_name});\n")
    reg.append("}\n")
    out.extend(reg)
    return "".join(out), contexts


VM_HELPER_CONTEXTS = {
    "vm_fn_80B8AF": ("RECOMP_NATIVE_CTX_VM_B8AF", 0x80B8AF),
    "vm_fn_80C43E": ("RECOMP_NATIVE_CTX_VM_C43E", 0x80C43E),
    "vm_fn_80D156": ("RECOMP_NATIVE_CTX_VM_D156", 0x80D156),
    "vm_fn_808691": ("RECOMP_NATIVE_CTX_VM_8691", 0x808691),
}

B8AF_TAIL_IMPL = r'''
static void sr_b8af_tail_resume(uint32_t entry_pc) {
    uint16_t pc = (uint16_t)entry_pc;
    if (pc >= 0xB903u && pc <= 0xBA82u && ((pc - 0xB903u) % 3u) == 0u) {
        unsigned i = (unsigned)((pc - 0xB903u) / 3u);
        for (; i < 128u; i++) {
            uint16_t ipc = (uint16_t)(0xB903u + 3u * i);
            if (recomp_native_tick(0x80B000u | ipc, recomp_code_cycles(0x80u, ipc, 3u)))
                return;
            g_wr8(g_abs((uint16_t)(0x3CE5u + 4u * i)), 0xF0);
        }
        pc = 0xBA83u;
    }
    switch (pc) {
    case 0xBA83u: goto T_BA83;
    case 0xBA84u: goto T_BA84;
    case 0xBA86u: goto T_BA86;
    case 0xBA8Au: goto T_BA8A;
    default: recomp_native_bad_pc(entry_pc); return;
    }
T_BA83:;
    if (recomp_native_tick(0x80BA83u, recomp_code_cycles(0x80u, 0xBA83u, 1u) + 12u)) return;
    g_cpu.DB = g_pull8(); g_nz8(g_cpu.DB);
T_BA84:;
    if (recomp_native_tick(0x80BA84u, recomp_code_cycles(0x80u, 0xBA84u, 2u) + 6u)) return;
    g_rep(0x20);
T_BA86:;
    if (recomp_native_tick(0x80BA86u, recomp_code_cycles(0x80u, 0xBA86u, 4u) + 6u)) return;
    g_push8(0x80); g_push16_jsr(0xBA89);
    recomp_native_frame_push(0x80BA8Au, 3u);
    func_table_call(0x81A910u);
    recomp_native_frame_pop();
    g_cpu.S += 3;
T_BA8A:;
    if (recomp_native_tick(0x80BA8Au, recomp_code_cycles(0x80u, 0xBA8Au, 1u) + 18u +
                           recomp_stack_cycles(g_cpu.S, 2u, false))) return;
}
'''

VM_CUSTOM_TEMPLATE = r'''
static void __BODY__(uint32_t entry_pc) {
    switch (entry_pc) {
__CASES__
    default: recomp_native_bad_pc(entry_pc); return;
    }
__LINES__
}
void __WRAP__(void) {
    uint32_t _prev_ctx = recomp_native_enter_ctx(__CTX__);
    __BODY__(__ENTRY__);
    recomp_native_leave_ctx(_prev_ctx);
}
'''


def split_multi_ticks(text):
    # Only the BRK-assist line in vm_fn_80D156 has two tick_at calls.
    lines = text.splitlines(keepends=True)
    out = []
    for line in lines:
        if line.count("recomp_tick_at(") > 1:
            idx = line.find("recomp_tick_at(", line.find("recomp_tick_at(") + 1)
            indent = re.match(r"\s*", line).group(0)
            out.append(line[:idx].rstrip() + "\n")
            out.append(indent + line[idx:])
        else:
            out.append(line)
    return "".join(out)


def _replace_function_block(text, sig, new_lines):
    lines = text.splitlines(keepends=True)
    out = []
    i = 0
    found = False
    while i < len(lines):
        if lines[i] == sig:
            found = True
            out.extend(new_lines)
            i += 1
            while i < len(lines) and lines[i] not in ("}\n", "}"):
                i += 1
            if i >= len(lines):
                raise ValueError("unterminated function block")
            i += 1
            continue
        out.append(lines[i])
        i += 1
    if not found:
        raise ValueError(f"function signature not found: {sig!r}")
    return "".join(out)


def transform_vm_file(path):
    text = open(path).read()
    text = split_multi_ticks(text)

    # Replace the old loop-based B8AF tail helper with a resumable body.
    text = re.sub(r"static void sr_b8af_tail\(uint16_t target\) \{.*?\n\}\n",
                  lambda m: B8AF_TAIL_IMPL.lstrip("\n"), text, count=1,
                  flags=re.S)
    text = text.replace(
        "sr_b8af_tail(_t);",
        "recomp_native_set_ctx(RECOMP_NATIVE_CTX_VM_B8AF_TAIL); "
        "sr_b8af_tail_resume(0x800000u | (uint32_t)_t);")

    custom_bodies = []
    for name, (ctx_macro, entry_addr) in VM_HELPER_CONTEXTS.items():
        sig = f"static void {name}(void) {{\n"
        lines = text.splitlines(keepends=True)
        start = lines.index(sig)
        j = start + 1
        body = []
        while j < len(lines) and lines[j] not in ("}\n", "}"):
            body.append(lines[j])
            j += 1
        if j >= len(lines):
            raise ValueError(f"unterminated {name}")
        new_lines, _, body_name = transform_routine(
            name, entry_addr, body, ctx_expr=ctx_macro)
        text = _replace_function_block(text, sig, new_lines)
        custom_bodies.append((ctx_macro, body_name))

    # Convert vm_exec into vm_body + a VM-context wrapper.
    text = text.replace(
        "static void vm_exec(uint16_t start_pc);\n",
        "static void vm_body(uint32_t entry_pc);\n"
        "static void vm_resume(uint32_t entry_pc);\n", 1)
    text = text.replace(
        "static void vm_exec(uint16_t start_pc) {\n"
        "    uint16_t _vm_pc = start_pc;\n",
        "static void vm_body(uint32_t entry_pc) {\n"
        "    uint16_t _vm_pc = (uint16_t)entry_pc;\n", 1)
    # Instrument the VM default external jump before generic line pass.
    text = text.replace(
        "            func_table_call_jsr(0x800000u | (uint32_t)_vm_pc);\n"
        "            g_cpu.S += 2;\n",
        "            recomp_native_frame_push(0x800000u | (uint16_t)(_ret + 1), 2u);\n"
        "            func_table_call_jsr(0x800000u | (uint32_t)_vm_pc);\n"
        "            recomp_native_frame_pop();\n"
        "            g_cpu.S += 2;\n", 1)

    lines = text.splitlines(keepends=True)
    out = []
    in_vm_body = False
    for line in lines:
        if line == "static void vm_body(uint32_t entry_pc) {\n":
            in_vm_body = True
            out.append(line)
            continue
        if in_vm_body and line in ("}\n", "}"):
            in_vm_body = False
            out.append(line)
            continue
        if in_vm_body and "recomp_tick_at(" in line:
            tm = TICK_RE.search(line)
            if not tm:
                raise ValueError(f"bad vm tick line: {line!r}")
            pc = int(tm.group(1), 16)
            nl = line.replace("recomp_tick_at(", "SR_NATIVE_TICK(", 1)
            if "func_table_call" in nl:
                nl, _ = insert_call_frames(nl, 0, pc)
            out.append(nl)
            continue
        out.append(line)
    text = "".join(out)

    # Add vm_resume wrapper after vm_body definition.
    marker = "static void vm_body(uint32_t entry_pc) {\n"
    lines = text.splitlines(keepends=True)
    start = lines.index(marker)
    j = start + 1
    while j < len(lines) and lines[j] not in ("}\n", "}"):
        j += 1
    wrapper = [
        "\nstatic void vm_resume(uint32_t entry_pc) {\n",
        "    uint32_t _prev_ctx = recomp_native_enter_ctx(RECOMP_NATIVE_CTX_VM);\n",
        "    vm_body(entry_pc);\n",
        "    recomp_native_leave_ctx(_prev_ctx);\n",
        "}\n",
    ]
    lines[j + 1:j + 1] = wrapper
    text = "".join(lines)

    # Point func-table VM entry wrappers at the resumable wrapper.
    text = re.sub(
        r"static void vm_entry_([0-9A-F]{4})\(void\) \{ vm_exec\(0x\1u\); \}",
        lambda m: f"static void vm_entry_{m.group(1)}(void) {{ "
                  f"vm_resume(0x80{m.group(1)}u); }}",
        text)

    reg = ["\nvoid vm_resume_register_all(void) {\n",
           "    recomp_native_register_context(RECOMP_NATIVE_CTX_VM, vm_body);\n"]
    for ctx_macro, body_name in custom_bodies:
        reg.append(f"    recomp_native_register_context({ctx_macro}, {body_name});\n")
    reg.append("    recomp_native_register_context("
               "RECOMP_NATIVE_CTX_VM_B8AF_TAIL, sr_b8af_tail_resume);\n")
    reg.append("}\n")
    text += "".join(reg)
    return text, custom_bodies


def main():
    if len(sys.argv) != 3:
        print("usage: stackless_codegen.py <in_gen.c> <out.c>")
        return 1
    if "vm_gen" in sys.argv[1]:
        text, custom = transform_vm_file(sys.argv[1])
        open(sys.argv[2], "w").write(text)
        print(f"stackless_codegen: VM ({len(custom)} helpers) -> {sys.argv[2]}")
        return 0
    text, contexts = transform_game_file(sys.argv[1])
    open(sys.argv[2], "w").write(text)
    print(f"stackless_codegen: {len(contexts)} game contexts -> {sys.argv[2]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
