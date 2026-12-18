# Phase 7 — Frame-Aware Suspension and Full Timeline Parity

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

> Phase 8 adds per-byte MVN/MVP suspension and lifts 219 active routines while
> keeping the 5,800/5,800 exact timeline result.

Scope: eliminate the boundary-split mismatch left by Phase 6 and enable
frame-spanning translated routines (poll loops/APU waits and indirect frame
handlers) safely.

## 1. Coroutine suspension at vblank/frame boundaries

Implemented in `third_party/snesrecomp/src/recomp_interp.c`:

- `tools/autogen_exact.py` now emits `recomp_tick_at(0xBBPPPP, cycles)` with the
  architectural instruction PC for every translated instruction.
- Top-level intercepts run their native C body on a reusable `ucontext`
  coroutine stack.
- At each instruction boundary, `recomp_tick_at` checks whether `inVblank` or
  `frames` changed since the body started/resumed. If so, it:
  1. syncs the architectural CPU state to LakeSnes and sets `PC/K` to the next
     native instruction,
  2. sets `intWanted` for a pending NMI/IRQ so the outer CPU dispatches the
     interrupt at the exact boundary (Shadowrun's NMI handler runs normally),
  3. yields the coroutine back to the hook and returns to `snes_runFrame`.
- When the CPU reaches the suspended PC after the interrupt/frame boundary, the
  hook restores the saved native CPU snapshot and resumes the coroutine.
- Nested hooks during a suspended frame's NMI handler run on the main stack with
  suspension disabled.

## 2. Restoring translated coverage

- `tools/gen_snesrecomp_regs.py` now accepts `--allow-spin` (alias
  `--spin-yielded`); poll/APU loops are kept native because suspension yields at
  vblank and resumes after the NMI/hardware updates the flag.
- Refined spin detection to ignore finite loops that mutate index/counter or
  accumulator state.
- Autogen now resolves benign M/X width merges at `REP/SEP #$30` or
  width-agnostic tail suffixes (`width_merge_safe`), lifting `$81D8FB`,
  `$81E66F`, and several previously rejected routines:
  - **265 lifted**, 6 unsupported (down from 12).
  - **195 active translated routines** (block-move call trees still pruned).
- Indirect JML handlers `$81D8FB` and `$81E66F` now execute natively instead of
  through the untimed interpreter, removing the DMA timing split at frame
  1,967.

## 3. Results

- Cumulative cycle difference at frame 1,967 dropped from **+119,160** master
  cycles to **−54 cycles**; frame boundaries now split at the same points.
- Early baseline window: **600 / 600** exact framebuffer matches.
- Full 5,800-frame scripted run (`boot_to_gameplay.txt`):
  - **5,800 / 5,800 same-frame framebuffer matches** — **zero mismatched frames**.
  - 195 active native routines; 346,823 interceptions; completed cleanly.
- `build/srhybrid` and `tools/phase3.sh` now use suspension, exact access-ordered
  timing, indirect-target profiling, and `--allow-spin` by default.

## 4. Remaining work

- Block-move (`MVN/MVP`) routines and their callers remain pruned (70 routines
  total still pruned; 6 not liftable) because their whole-block tick can still
  span frames inside one instruction; fixing them needs per-byte suspension or
  an explicit block-copy timing loop.
- The frame loop is still driven by LakeSnes `snes_runFrame` with timed
  interception. Next: expand translation to the remaining routines and move the
  frame/main driver into native C, removing the genuine CPU/interception layer.
- PPU/audio parity against bsnes remains to be verified for the final native
  runtime.
