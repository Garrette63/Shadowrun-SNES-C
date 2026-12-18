# Phase 12 — Portable Native Save States

Scope: make strict-native save slots load across native rebuilds of the same
ROM by replacing host-C-stack snapshots with an architectural, symbolic
execution context.

## Save format (native context v2)

`recomp_native_context_save()` writes `NTC2`:

- Architectural CPU state (`C/X/Y/S/DP/DB/PB` + flags) for the global CPU and
  each logical main/NMI thread, serialized field-by-field rather than as a raw
  C struct.
- Per-thread exact instruction PC, active routine context id, frame baseline,
  and a bounded continuation stack of `{caller context, continuation PC, POP}`
  frames.
- No `ucontext_t`, no host stacks, no host code addresses, and no executable
  build hash compatibility check. Native context size is ~6 KiB instead of the
  former ~2 MiB raw stack image.

Legacy v1 contexts are rejected with a clear error because their raw C stack
cannot be relocated into a different executable.

## Resumable generated code

`tools/stackless_codegen.py` post-processes `game_gen_native.c` and
`vm_gen.c`:

- Each routine becomes a `*_body(uint32_t entry_pc)` with a switch mapping
  instruction PCs to labels, plus a tiny wrapper that enters the routine's
  context id.
- `recomp_tick_at()` calls become `SR_NATIVE_TICK`: on a frame/NMI boundary,
  `recomp_native_tick()` saves architectural CPU + PC and `longjmp`s to the
  scheduler.
- Native calls remain ordinary C calls, wrapped with
  `recomp_native_frame_push/pop` recording caller context, continuation PC, and
  the caller's emulated-stack pop bytes. If a boundary unwinds the C stack, the
  scheduler resumes the exact continuation chain on the next run/process.
- The script VM uses stable special context ids and keeps its shared state
  machine resumable; custom helpers (`B8AF` tail, `C43E`, `D156` BRK, `808691`)
  get resumable bodies too.
- `gen_resume_register_all()` and `vm_resume_register_all()` register all
  context ids at startup; `tools/shadowrun_native.c` calls them.

## Verification

- `bash tools/phase9_native.sh` passes all strict-native scenarios:
  - `boot_to_gameplay` 5800/5800
  - `boot_to_newgame` 3000/3000
  - `title_cursor_down` 2400/2400
  - `gameplay_extended` 10000/10000
  - `gameplay_fuzz2` 14000/14000
  - zero interpreter-fallback calls.
- Slot saved by build A at frame 500 and loaded by a differently linked build
  B: 100/100 framebuffer hashes match reference frames 500–599.
- Slot saved by build A in gameplay (frame 3600) loaded by build B and by the
  final pipeline build: 100/100 framebuffer hashes match reference frames
  3600–3699.
