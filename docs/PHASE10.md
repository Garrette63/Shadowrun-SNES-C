# Phase 10 — Full Native Script VM and Zero-Fallback Timeline

Scope: close the remaining interpreter-fallback gaps in the native frame driver
by lifting the script VM, return-address continuation helpers, and the last
direct-call routines into native C.

## 1. Expanded target discovery and registration

- `tools/phase9_native.sh` now profiles with `SMK_PROFILE_INDIRECT=1`, capturing
  both direct `JSR/JSL` targets and indirect table/continuation targets
  (`work/gen/routines_ind.txt`, 354 targets).
- Adding the bank-`$00` reset/NMI entries, the bank-`$80` soft-reset target
  (`$80E34C`), and main-thread spine entries gives 313 autogen-lifted routines;
  the remaining 46 are handled by the flat VM/continuation code below.
- Native startup registers the full `gen_register_all()` set (not only the
  dependency-pruned subset), and `vm_register_all()` runs afterwards to replace
  VM and continuation addresses with their flat native implementations.

## 2. Autogen extensions

- `PEA cont ; PHA ; RTS` dynamic-call idiom (`$80C1C9`): lowered to a real
  emulated dynamic JSR (push continuation, call `A+1`, pop continuation) and a
  goto to the continuation block.
- `SEC : XCE` reset transition (`$809D9D`): enters emulation mode with forced
  8-bit M/X, and the `JML $80E34C` target is lifted as a bank-`$80` entry so
  soft reset uses fast-ROM timing.
- `tools/autogen_exact.py` now exposes reusable timing helpers without running
  its CLI on import.

## 3. Native script VM (`tools/autogen_vm.py`)

The Shadowrun script VM shares a persistent emulated 65816 stack across
handlers and uses `RTS`-based continuation switching, so its handlers cannot be
lifted as independent C functions. `tools/autogen_vm.py` decodes all reachable
VM code and emits one flat C state machine into `work/gen/vm_gen.c`:

- Roots: `$80F342` entry/prologue, `$80F353` dispatcher, all entries of the
  `$F27E` 16-bit opcode table, `$F4F9` indirect command dispatcher,
  `$80C33A`/`$80C3D1` continuation helpers, and continuation resume points
  `$80F45F`/`$80F4D3`.
- **791 instructions** decoded with relaxed M/X/PHP state validation; stack
  depth is intentionally not statically constrained because the script stack is
  persistent across opcodes.
- Every instruction advances the timed clock with the exact per-PC cycle
  expression; register/memory semantics use the same generated helpers as
  ordinary lifted routines.
- Internal control flow is compiled to C labels and a central dispatch switch:
  - `JMP ($F27E,X)` selects the next native handler block directly;
  - inline `JSR` targets push a real 16-bit return frame and jump;
  - `RTS` exits the VM call frame (and continuation helpers naturally model
    the intentional stack-unwind tricks);
  - `JMP ($00A2)` dispatches the external script command table: inline targets
    (e.g. `$80C3D1`) jump inside the state machine, while external command
    targets are called with the pending return frame, then return to the saved
    continuation.
- Every decoded VM PC is registered in the func table via `vm_register_all()`,
  so external calls/resumes enter the same flat state machine at the exact
  architectural PC.

## 4. Remaining direct routines lifted natively

- `$80B8AF`: generated prelude plus arithmetic target calculation; its dynamic
  `JMP ($000E)` selects an entry in the `$B903–$BA82` `STA abs` block. The
  native tail executes the selected store range with exact per-instruction PC
  timing, then `PLB`, `REP #$20`, `JSL $81A910`, and returns. All store
  addresses are derived from the aligned block layout (128 `STA $3Cxx` slots).
- `$80C43E`: lifted with relaxed stack-depth state merging (the conflicting
  path is the unreachable `$06 == 0` branch; all real callers pass nonzero), so
  the normal `PHA`/`PLA` and command-dispatch path runs natively.
- `$80C33A` and `$80C3D1`: included as inline blocks in the VM state machine;
  their `PLA`/`RTS` continuation behavior is modeled with the real emulated
  stack and the VM's outer return convention.

## 5. Verification

- `bash tools/phase9_native.sh` regenerates:
  - `work/gen/game_gen_native.c` (313 lifted routines),
  - `work/gen/vm_gen.c` (791 VM instructions + `$80B8AF` + `$80C43E`),
  - `build/srrun_native`.
- Full 5,800-frame `boot_to_gameplay` result:
  - **5,800 / 5,800 same-frame framebuffer matches**;
  - **0 interpreter-fallback calls** (checked with `SMK_INTERP_ADDRDBG=1` on
    the full run);
  - clean exit; native final WRAM checksum `E4FDD382`.
- The timed interpreter fallback code remains as a safety net for paths not
  covered by the scripted timeline, but it is not entered during the verified
  5,800-frame run.

## 6. Remaining work

Superseded by `docs/PHASE11.md`, which adds strict native-only dispatch,
script-command table seeding, static call closure, broader scenarios, the native
launcher, and audio/PPU verification findings.
