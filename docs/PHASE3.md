# Phase 3 — First Playable Hybrid (Translated C + Genuine Hardware Backend)

> **Deprecated runtime path (historical).** This phase documents the hybrid
> translated-C + genuine-CPU path. The hybrid build (`tools/phase3.sh`,
> `tools/play.sh`, `build/srhybrid`, `--intercept`) is deprecated; the only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

> Note: after the Phase 4 spin-detector false-positive fix, the frame-aligned safe
> registration contains **166** routines (5 previously misclassified routines recovered).
> The Phase 3 results below were measured with the original 161-routine set;
> `build/srhybrid` now defaults to the frame-aligned 166-routine set.

Scope: bootstrap the C implementation using the snesrecomp toolkit, lift 65816 routines
to C with its autogen lifter, validate them in lockstep, and reach the first playable
checkpoint: the game boots, shows the title screen, selects New Game, and enters the morgue
dialogue while **161 translated C routines intercept the genuine execution**.

Status: **hybrid playable checkpoint reached**; not a standalone port yet.

- 253 of 265 profiled routines lifted to C by `autogen.py`.
- 161 routines registered as active translated intercepts after spin-loop/call-graph pruning.
- Lockstep validation on reached routines: **0 memory/register/M-X failures**.
- 3,000-frame scripted run: **55,919 translated-routine interceptions**, title screen and
  morgue dialogue reached (`docs/images/hybrid_title.png`, `docs/images/hybrid_morgue.png`).

## 1. Toolkit adoption and build

Rather than re-implement hardware glue, we adopted `sp00nznet/snesrecomp`
(https://github.com/sp00nznet/snesrecomp), which wraps a LakeSnes fork as a linkable
hardware backend and provides:
- `g_cpu` state + `bus_read8`/`bus_write8` routing to real PPU/APU/DMA/joypad/timers;
- `RECOMP_PATCH`/dispatch table for translated C functions;
- timed interception of genuine execution (`recomp_timed_add_intercept`) and lockstep
  validation against the genuine routine;
- `tools/autogen.py` 65816→C lifter with M/X and stack tracking, plus `gen_ops.h`.

Local additions (all tracked in `tools/`):
- `tools/patches/snesrecomp-intercepts.patch`: raises timed-intercept table limit from 128
  to 1024 (needed for 161 active routines).
- `tools/srrun.c`: headless harness for snesrecomp (`--profile`, `--intercept`,
  `--validate`, CSV WRAM/framebuffer hashes, `--frames`).
- `tools/refscript_to_padenv.py`: converts `refrun` input scripts to
  `SNESRECOMP_PAD_SCRIPT` syntax (+1 frame offset).
- `tools/gen_snesrecomp_regs.py`: generates safe-only function registration, intercept list,
  and validation list; detects deadlock-prone spin loops and prunes their callers.
- `tools/phase3.sh`: end-to-end reproducible pipeline.

Build note: the snesrecomp toolkit was built headless with
`cmake -DSNESRECOMP_MENU=OFF -DCMAKE_EXE_LINKER_FLAGS=-lm` (needed `-lm` for dsp1 math).

## 2. Profiling and autogen

- `build/srrun --headless --rom ROM --frames 5800 --profile 400` with the Phase 2 input
  script (converted to `SNESRECOMP_PAD_SCRIPT`) found **265 distinct direct JSR/JSL
  targets** with their real entry M/X states.
- `third_party/snesrecomp/tools/autogen.py` lifted **253 of 265** routines into
  `work/gen/game_gen.c` (~1 MB of C). The 12 refusals are genuine structural hazards
  reported by autogen (return-address tricks, XCE/TCS, multi-width shared blocks, stack
  imbalance). Everything lifted is generated from the user ROM into gitignored `work/gen/`.

## 3. Lockstep validation

Validation (`--validate`, `SNESRECOMP_VALIDATE_MAX=20`, 600 frames) runs the native body on
a saved machine snapshot, restores, runs the genuine routine, and compares WRAM, VRAM,
CGRAM, OAM, I/O register writes and CPU registers. Routines reached in that window passed
with no differences:

```text
VALIDATE 809DE8 calls=20 mem_fail=0 reg_fail=0 mx_fail=0 skipped=0
VALIDATE 81EFFB calls=20 mem_fail=0 reg_fail=0 mx_fail=0 skipped=0
VALIDATE 809D8E calls=20 mem_fail=0 reg_fail=0 mx_fail=0 skipped=0
VALIDATE 81F0E3 calls=20 mem_fail=0 reg_fail=0 mx_fail=0 skipped=0
VALIDATE 81EFBB calls=20 mem_fail=0 reg_fail=0 mx_fail=0 skipped=0
```

(`80C11F` was reported `skipped` because the lifted body redirects/falls back — it stays
genuine. Routines not reached before frame 600 show `calls=0`.)

## 4. Spin-wait deadlock and call-graph pruning

A native translated routine cannot service CPU interrupts mid-body: `recomp_tick` advances
PPU/APU time, but NMI/IRQ handlers only run when control returns to the emulated CPU.
Routines that spin on RAM flags updated by interrupt handlers therefore deadlock in C.
Examples found while debugging:

- `$81EE7C`: `LDA $7E1C92; CMP $7E1C92; BEQ ...`
- `$81B05D`: same pattern

`tools/gen_snesrecomp_regs.py` detects zero-write RAM-poll loops in generated C and then
prunes their transitive callers (if a native routine calls a spin routine via the function
table, it would deadlock inside the callee). Results:

- 22 spin-wait routines detected (including APU/vblank waits)
- 92 routines excluded by call-graph closure
- **161 safe translated routines** remain active (registered in the function table, timed
  intercept list, and validation list)

Unsafe/unregistered routines execute genuinely on the timed CPU, so behavior is preserved
while the safe translated subset runs natively.

## 5. Playable hybrid run

`build/srhybrid --headless --rom 'Shadowrun (USA).sfc' --frames 3000 --intercept` with the
Phase 2 input script (title → New Game):

- 161 active translated intercepts, **55,919 interceptions** over 3,000 frames.
- Reaches the title screen at frame 2400 (`docs/images/hybrid_title.png`) and the morgue
  scene with dialogue by frame 2999 (`docs/images/hybrid_morgue.png`).
- Completes the full run cleanly (no hangs after pruning).

Important honesty about what this is:
- It is a **hybrid**, not a standalone C port: translated routines run as native C, but
  untranslated code still runs on the genuine 65816 CPU and all hardware (PPU/APU/DMA) is
  still emulated by LakeSnes through snesrecomp.
- Frame timing is not yet byte-exact: autogen's `recomp_tick` cycle estimates are approximate,
  so the hybrid drifts relative to the genuine baseline during transitions (600-frame boot
  comparison: 536/600 framebuffer hashes equal at the same frame index; few-byte WRAM
  scratch differences). Exact parity work is still required.

## 6. Next steps

1. **Interrupt-safe native routines:** add a yield mechanism so native bodies can let the
   timed CPU service pending NMI/IRQ, unlocking the 22 spin routines and their 92 callers
   (raising translated coverage substantially).
2. **Timing parity:** replace approximate per-instruction cycle costs with exact timing or
   calibrate against bsnes/LakeSnes frame boundaries so hybrid and baseline framebuffers/WRAM
   match exactly.
3. **Remove genuine CPU dependency:** after coverage expands, drive the game entirely from
   generated C + a portable runtime (then replace emulated hardware subsystems with
   portable implementations where appropriate; audio must target bsnes accuracy).
4. **Expand scenarios and validation:** run combat, menus, shops, map transitions; lockstep
   validate every translated routine over longer runs.
5. **Windowed playable build:** the snesrecomp SDL platform layer is built; a windowed
   hybrid binary can be produced by linking `platform_sdl.c` and omitting `--headless`
   (useful for hands-on playtesting while development continues).

## 7. Reproduce

```sh
bash tools/phase3.sh
```

The script clones/builds snesrecomp if missing, profiles the ROM, runs autogen, generates
safe registrations, compiles `build/srhybrid`, prints validation results, and runs the
scripted hybrid playthrough. Generated files live in gitignored `work/gen/`.

