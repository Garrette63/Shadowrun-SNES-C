# Phase 4 — Interrupt-Safe Translated Routines (Experimental Yield + Frame-Boundary Finding)

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

> Superseded in part by Phase 5: exact instruction timing plus tighter poll/block-move
> pruning now gives 600/600 early framebuffer matches and 5,087/5,800 same-frame matches.
> The yield path remains experimental behind `EXPERIMENTAL_YIELD=1`.

Scope: try to remove the main blocker from Phase 3 — native routines that deadlocked while
waiting for RAM flags updated by NMI/IRQ handlers — by letting native bodies service
interrupts, and measure the effect on fidelity.

Status: **mechanism implemented and tested; default hybrid reverted to the frame-aligned
166-routine build after finding why yield-based interception breaks outer-frame parity.**

- Added runtime helper `recomp_timed_yield`.
- Injected yields into 18 RAM-poll spin loops.
- Active translated routines experimentally rose from **166 to 207**.
- Experiment revealed a fundamental timing problem: routines that wait on frames and yield
  NMI internally can consume **multiple game frames inside one outer frame call**, breaking
  frame alignment (only 14/1100 early frames matched baseline vs 418/600 for the 166-routine
  build). `build/srhybrid` / `tools/play.sh` therefore remain on the 166-routine safe set;
  the yield path is experimental pending frame-aware suspension.

## 1. Interrupt-yield mechanism (experimental)

A native C body runs outside the CPU opcode loop: `recomp_tick()` advances PPU/APU timing
and can latch `nmiWanted`/`irqWanted` on the LakeSnes CPU, but the handler is never
dispatched until control returns to the emulated CPU. Loops such as:

```asm
wait: LDA $7E1C92
      CMP $7E1C92
      BEQ wait        ; waits for NMI handler to increment $1C92
```

therefore deadlocked when translated.

Local snesrecomp patch additions (`tools/patches/snesrecomp-intercepts.patch`):

```c
bool recomp_timed_yield(void) {
    /* sync live g_cpu state to LakeSnes CPU */
    /* if nmiWanted or (irqWanted && !I): run interrupt entry + real handler */
    /* stop when RTI restores the sentinel PC, not by SP unwinding */
    /* restore the native register snapshot; memory/PPU/APU side effects persist */
}
```

Implementation details:
- Shadowrun's NMI handler at `$00:C0E2` switches the stack (`TCS` to `$1CD7`), so SP-unwind
  completion checks exit midway through the handler. Completion is detected with a sentinel
  return PC restored by `RTI` instead.
- The outer native register snapshot is restored after the interrupt; handler side effects on
  WRAM/PPU/APU remain.
- Nested native routines invoked inside the handler run via the normal timed hook; yields
  are depth-limited.

## 2. Yield injection and detection fixes

- `tools/patch_spin_loops.py` rewrites the back-edge of zero-write RAM-poll loops:
  `if (cond) goto L;` → `if (cond) { recomp_timed_yield(); goto L; }`.
- 18 loops injected.
- Fixed a detection bug in `tools/gen_snesrecomp_regs.py` that flagged 4 labels without a
  backward branch; true spin count is 18.
- `gen_snesrecomp_regs.py --spin-yielded` keeps yielded spin routines usable and recomputes
  call-graph pruning (253 lifted, 18 spin loops, 46 pruned for unsupported/non-generated callees, 207 usable).

## 3. Why frame alignment broke (key finding)

In genuine execution, a wait-for-vblank routine spins **across** `snes_runFrame` calls:
`snes_runFrame` returns when vblank starts, and the NMI handler runs at the start of the next
frame call. With `recomp_timed_yield`, the whole spin routine runs inside one interception:
its `recomp_tick` can enter vblank, yield runs the NMI handler (and potentially completes
frame logic), then the routine continues/returns before `snes_runFrame` regains control.
Frame boundaries are effectively swallowed, so the outer frame counter no longer tracks game
frames.

Measured early-frame framebuffer matches against the genuine baseline with the same script:

| Build | Active translated routines | Early-frame FB matches |
| --- | ---: | ---: |
| 166-routine safe build | 166 | 418 / 600 |
| 207-routine yield build | 207 | 14 / 1100 |

Screenshots confirmed the yield build had already skipped into a street-fight scene by
frame 300 (baseline was still on publisher logos), including a transient garbled-tile frame.

Consequences:
- For the **hybrid** (where the genuine timed CPU still owns frame boundaries), routines that
  wait on NMI/IRQ should stay genuine. Default `build/srhybrid` is restored to the 166-routine
  safe registration (`work/gen/game_gen.c` + `work/gen/gen_regs_all.c`).
- `tools/phase3.sh` keeps the yield path behind `EXPERIMENTAL_YIELD=1`.
- For a fully native port, frame pacing is controlled by the C runtime itself; wait routines
  can then be translated normally if the runtime adopts frame-aware suspension/yield semantics
  (coroutine-style suspension at vblank boundaries) or translates the frame loop to C so
  frames are explicit.

## 4. Validation / testing of the yield experiment

- Lockstep validation (`SNESRECOMP_VALIDATE_MAX=5`, 300 frames) on the yield build: all reached
  routines showed `mem_fail=0 reg_fail=0 mx_fail=0`; a couple `skipped`; no time/ordering
  comparison is performed by the validator, which is why it did not reveal the frame-boundary
  problem.
- 3,000-frame and 5,800-frame yield runs completed without deadlocks (**293,341** and
  **596,054** intercepts respectively), but are not frame-faithful.
- Artifacts from the experiment: `docs/images/hybrid_yield_street.png`, `work/gen/game_gen_yield.c`,
  `work/gen/gen_regs_yield.c`, `build/srhybrid_y`.

## 5. Updated pipeline, current state, and next steps

`tools/phase3.sh` now defaults to the frame-aligned 166-routine hybrid:
1. profile → 2. autogen → 3. `gen_snesrecomp_regs.py` (no spin-yielded) → 4. build
`build/srhybrid` → 5. validation → 6. scripted run.

Set `EXPERIMENTAL_YIELD=1` to run the 207-routine yield experiment instead.

Current state:
- **Default playable build:** frame-aligned 166-routine hybrid (`build/srhybrid`,
  `tools/play.sh`).
- **Timing parity:** the 166-routine hybrid still has residual drift from approximate
  `recomp_tick` costs (418/600 early-frame exact matches vs baseline). Exact instruction
  cycle calibration is the next fidelity task.
- **Frame-aware suspension:** needed before the 18 spin routines/46 callers can be enabled in
  a hybrid. Alternative path: move the whole frame loop into C and drop intercepted genuine
  execution, making frames explicit and testable against bsnes.
- **Remaining 46 pruned routines:** these call non-generated/unsupported code; opening them up
  is independent of yield/suspension and needs better lifting of those callees.
- **Long-term:** expand lockstep/scenario validation, remove genuine CPU/interception
  dependency, and verify PPU/audio parity against bsnes rather than LakeSnes.
