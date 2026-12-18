# Phase 8 — Native Block Moves, Indirect Tables, and Coverage Expansion

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

Scope: extend the Phase 7 suspension model to block moves and indirect control
tables, and push translated coverage toward full-native execution.

## 1. MVN/MVP per-byte suspension

`MVN/MVP` are re-executed by the 65816 once per byte, but translated C runs them
as a loop. In access mode:

- `g_mvn/g_mvp` now execute one byte per iteration with:
  - `recomp_block_move_begin_iteration()` — boundary check + 3-byte fetch cost,
  - `g_rd8/g_wr8` — timed source/destination accesses,
  - index/C update and two idle cycles,
- the generated `MVN/MVP` tick is `0` because the helper performs all timing.
- This lets a block move suspend mid-transfer at a vblank boundary, preserving
  the exact frame split like genuine repeated instructions.
- The 5 block-move routines and their caller tree are now enabled.

## 2. Wider autogen lifting and indirect profiling

- `tools/autogen.py` (`width_merge_safe`) accepts benign M/X state merges at
  `REP/SEP #$30` or width-agnostic suffixes; 265 routines now lift (only 6
  remain unsupported).
- Spin-loop detection ignores finite loops that mutate counters/indices.
- Profiler now records `JSR (abs,X)`, `JMP (abs)`, `JMP (abs,X)`, and
  `JML [abs]` targets. `$81D8FB`/`$81E66F` frame handlers execute natively.
- `tools/gen_snesrecomp_regs.py` ignores dynamic call arguments (`0x800000 |
  g_rd16(...)`) when checking for missing direct callees, and supports
  `--allow-spin` / `--allow-block-move`.

## 3. Results (default build)

- **219 active translated routines** (46 still pruned around 6 unlifted routines
  and jump-table continuation targets).
- Early 600-frame baseline: **600 / 600 exact framebuffer matches**.
- Full 5,800-frame `boot_to_gameplay.txt` run:
  - **5,800 / 5,800 same-frame framebuffer matches — zero mismatches**.
  - 5,800 frames complete cleanly; no interpreter aborts.
- `build/srhybrid` / `tools/phase3.sh` default to exact access timing,
  frame-aware suspension, native poll/APU loops, and per-byte native block moves.
- Validation skips poll loops (they wait on interrupts that lockstep validation
  does not service) while still validating all other active routines.

## 4. Experiments kept out of default

- Opt-in indirect-table profiling (`SMK_PROFILE_INDIRECT=1`, covering
  `JSR/JMP (abs/abs,X)`) found 83 more targets and expanded lifting to 305
  routines/265 active. Many targets rely on return-address/stack tricks and
  remain unliftable; enabling these dynamic dispatchers produced a late
  regression at frame 2,620 (`5,800` frames: only 2,620 matched), so they remain
  pruned in the default build.
- Enabling boot wait routine `$81E77D` (150-iteration `JSL $81EE7C` loop) shifts
  boot animation phase at frame 205; it stays pruned by default (`--force-prune`).

## 5. Remaining work

1. Lift/hand-port the 6 unsupported routines and stack-based indirect
   continuation targets (return-address tricks, `XCE`, custom `TCS`).
2. Enable the remaining indirect dispatchers safely and close the last 46 pruned
   routines.
3. Move the NMI/main frame loop into native C and remove `snes_runFrame` /
   interception (full-native runtime).
4. Verify PPU/audio parity against bsnes and expand scenario validation.
