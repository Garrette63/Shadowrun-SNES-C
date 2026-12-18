# Phase 6 — Access-Ordered Timing and Indirect Handler Translation

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

> Phase 7 follow-up: frame-aware suspension fixed the vblank split; the full
> 5,800-frame scripted run now matches **5,800/5,800** framebuffer frames.

Scope: follow up Phase 5's exact-cycle model by moving bus/stack timing to the
actual access point, discover routines hidden behind indirect frame-handler
jumps, and diagnose the remaining 1–3 frame parity differences.

## 1. Access-ordered timing

`tools/autogen_exact.py` now defaults to `SR_TIMING_MODE=access`:

- `recomp_tick()` charges instruction fetch and internal idle cycles.
- `gen_ops.h` memory/stack helpers call a new `recomp_tick_access()` immediately
  before each generated bus read/write, advancing the master clock by the same
  access-time rule LakeSnes uses.
- `g_rd8/g_rd16/g_wr8/g_wr16/g_push8/g_pull8/g_mvn/g_mvp` are all covered;
  validation keeps access timing disabled (`g_recomp_native_timed == false`).
- MVN/MVP in access mode charge fetch+idle per byte and time their read/write
  through the helpers.

Measured parity is identical to the Phase 5 total-cycle build (600/600 early
frames, 5,087/5,800 same-frame), confirming parity is no longer sensitive to
intra-instruction tick placement.

## 2. Indirect JML profiling

The per-frame handler is reached through `$80C11F: JML [$006E]`, so the direct
JSR/JSL profiler never saw it (the trampoline was executed in the untimed
interpreter fallback). The profiler now also tallies `JML [abs]` targets.

Newly found targets: `$80C122`, `$81DD11`, `$81E66F`, `$81E7FA`, `$81D8FB`,
`$81DA93`.

- 4 lifted by autogen: `$80C122`, `$81DD11`, `$81E7FA`, `$81DA93`.
- 2 remain unsupported (`$81E66F`, `$81D8FB`: repeated M/X/stack state).
- Total lifted: 257; 25 poll loops + 118 call-graph pruned; **139 active
  translated routines**.

## 3. Remaining 1–3 frame differences: diagnosis

Added optional cycle/position columns to `tools/srrun.c` CSV
(`SNESRECOMP_CSV_CYCLES=1` → `frame,wram,fb,cycles,vpos,frames,inblank`) and
extended `SMK_RECOMP_FRAMEDBG` to report elapsed cycles and vblank transitions.

Findings at the first divergence (frame 1,967):

- Through frame 1,966 cumulative master cycles match baseline within ~20 cycles
  (normally a few master cycles per frame).
- At frame 1,967 the outer-frame boundary splits differently:
  - baseline ends at `vPos=137, inVblank=0` after 595,558 cycles;
  - hybrid ends at `vPos=225, inVblank=1` after 714,726 cycles;
  - the two-frame total (714,712 cycles) matches, and from frame 1,968 onward
    the hybrid is offset by exactly one frame worth (~357,360 cycles).
- The shift is therefore a **vblank/frame-boundary split mismatch**, not a
  cycle-count error. A native body burning significant work (or a frame-handler
  path) inside one interception crosses the vblank boundary that genuine
  `snes_runFrame` observes between CPU instructions.
- Pruning the largest observed offenders (`$81EB58`, `$81EDE3` ~540k cycles)
  only moves the work into other translated callees; the boundary split and
  713 differing animation/fade frames remain. Further static pruning cannot
  solve this.

## 4. Current state and next step

- Default `build/srhybrid` / `tools/phase3.sh` use access-ordered exact timing,
  indirect-target profiling, and the 139-routine safe set.
- Verified: 600/600 early framebuffer matches; full 5,800-frame run completes
  cleanly (372,546 intercepts in the plus-target build) with 5,087 same-frame
  matches, 5,798 frames present somewhere in baseline, all offsets 0–3 frames.
- Proper fix for the residual boundary split: **frame-aware suspension** of a
  native body at the vblank boundary (coroutine/continuation), or moving the
  frame loop itself into native C so frames are explicit rather than driven by
  `snes_runFrame`.
