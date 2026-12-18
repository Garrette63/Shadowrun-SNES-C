# Phase 5 — Exact Instruction Timing and Frame-Parity Milestone

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

> Phase 6 follow-up: timing is now access-ordered by default and indirect JML
> handler targets are profiled/translated. Phase 7 adds frame-aware suspension
> and reaches 5,800/5,800 exact framebuffer frames.

Scope: replace the approximate per-instruction `recomp_tick()` costs with the
genuine 65816/LakeSnes timing model, and restore frame alignment while keeping
translated routines active.

## 1. Exact cycle model

Stock snesrecomp autogen charges each instruction a rough static estimate
(size × access time plus a data-width guess). That badly undercounts stack
traffic, JSR/JSL/RTS/RTL, taken branches, and block moves (MVN/MVP), which the
CPU re-executes once per byte.

`tools/autogen_exact.py` wraps the stock autogen and replaces only its
`cycles()` callback with generated C expressions that ask the runtime for the
same timing rules LakeSnes uses:

- `recomp_access_cycles` mirrors `snes_getAccessTime` (including fast/slow ROM
  state, WRAM, and I/O regions).
- Fetch bytes, data width, stack pushes/pulls, RMW idle cycle, addressing-mode
  idles (DP low byte, indexed page crossing with 8/16-bit index mode, indirect
  modes), conditional branch-taken idle, call/return stack traffic, and XBA's
  second internal cycle are all charged explicitly.
- MVN/MVP charge their real per-byte cycle count (`recomp_block_move_cycles`),
  including source/destination access times and 8/16-bit X/Y wrapping.

Runtime helpers were added to `third_party/snesrecomp/src/bus.c` /
`include/snesrecomp/bus.h`; the local snesrecomp patch now contains them.

## 2. Frame-boundary safety pruning

Even with exact cycles, a native C body cannot stop at a vblank boundary. Any
routine that waits for hardware/APU across frames or executes a long block move
inside one interception can swallow frame boundaries and shift the outer frame
timeline.

`tools/gen_snesrecomp_regs.py` now treats as genuine-only (and prunes transitive
callers of):

- all no-write RAM poll loops (the existing spin-loop exclusion),
- no-write polling loops on APU ports `$2140-$2143` (SPC handshake/upload waits),
- routines containing `MVN/MVP` block moves.

Short `$4212` PPU/joypad status waits remain native because `recomp_tick`
advances that hardware within a few scanlines.

## 3. Runtime robustness/diagnostics

- `recomp_interp.c`'s `$4212` status advance now also decrements `autoJoyTimer`,
  so an interpreted fallback path polling bit 0 (auto-joy busy) terminates.
- `SMK_RECOMP_FRAMEDBG=1` logs any intercepted routine whose native execution
  advances `snes->frames`, which was used to identify span-prone routines.

## 4. Results

Measured against the genuine scripted baseline (same `boot_to_gameplay.txt`
input script and frame numbering):

| Metric | Old approximate build | Exact timing + safe pruning |
| --- | ---: | ---: |
| Early 600-frame framebuffer matches | 418 / 600 | **600 / 600** |
| 5,800-frame same-frame matches | 847 / 5,800 | **5,087 / 5,800** |
| 5,800-frame frames seen anywhere in baseline | 5,372 / 5,800 | **5,798 / 5,800** |
| Timeline offsets | up to ~130 frames | **0–3 frames only** |
| First divergence | frame 6 | frame 1,967 |

Current default registration:
- 253 routines lifted; 12 remain unsupported by autogen.
- 25 poll-loop routines + block-move routines and transitive callers pruned.
- **136 active translated routines** under exact timing.
- 5,800-frame scripted run: completed cleanly with **409,238** interceptions,
  no interpreter aborts or deadlocks.

## 5. Remaining gaps

- 713 of 5,800 frames differ only by 1–3 frame timing shifts (mostly fade/
  transition/animation phase), first at frame 1,967. A likely cause is that
  recomp_tick() advances an instruction's full cycles before its semantics
  (e.g., PPU register writes), which can move a write across a vblank boundary.
  The next step is access-ordered timing or frame-aware suspension.
- 12 unsupported autogen routines and remaining pruned routines are unchanged.
- PPU/audio parity against bsnes remains a later verification step.
- `tools/phase3.sh` now defaults to `tools/autogen_exact.py`, rebuilds the local
  snesrecomp libraries incrementally, and produces the exact-cycle hybrid.
