# Phase 9 — Native C Frame Driver (CPU-Free Frame Loop)

Scope: remove the LakeSnes `snes_runFrame` / genuine-CPU frame loop from the
normal runtime path and drive Shadowrun's frames from native C while preserving
the exact 5,800-frame scripted timeline.

## 1. Native frame scheduler

New runtime API in `third_party/snesrecomp/include/snesrecomp/bus.h`:

- `recomp_native_set_entries(main_entry, nmi_entry)`
- `recomp_native_frame()`
- `recomp_native_mode()`

Implementation in `src/recomp_interp.c`:

- **Two suspendible native coroutines** sharing the emulated CPU state: the
  persisted main thread (`s_nt_main`) and the NMI handler thread (`s_nt_nmi`).
  Either thread yields at PPU frame / vblank boundaries via `recomp_tick_at()`;
  the outer `recomp_native_frame()` mirrors `snes_runFrame`'s active/vblank
  loops and returns for presentation exactly at the same boundaries.
- **Suspendible NMI handler**: the NMI callback can span multiple frames. When
  it crosses a frame boundary it yields back to the scheduler and resumes on the
  next outer frame, matching genuine CPU splitting across `snes_runFrame` calls
  (fixes the frame-1,740 multi-frame NMI callback regression).
- **Exact interrupt entry**: opcode fetch access time + idle 6 + four stack
  writes + two NMI-vector byte reads, with the interrupted bank byte pushed on
  the main stack. The NMI handler is entered with I=1, D=0, K=0.
- **Per-frame APU catch-up**: mirrors `snes_runFrame`'s end-of-frame
  `snes_catchupApu()`; APU catch-up batches on SPC opcode boundaries, so
  omitting this shifted SPC/DSP state by frame 2,613.
- `snesrecomp_realframe_end()` calls `recomp_native_frame()` when native entries
  are registered, otherwise the original `snes_runFrame()` path.

## 2. Bank-0 reset/NMI lifting and main thread

- Autogen now supports the reset-style `CLC : XCE` transition into native mode
  and balanced absolute-stack `TCS` (depth 0).
- Reset vector `$00:E34C` and NMI vector `$00:C0E2` are lifted as **bank `$00`**
  routines so instruction fetches use real slow-ROM 8-cycle timing (not the
  fast-mirror `$80` 6-cycle timing); the NMI handler also pushes bank `$00`.
- `80A0B6` (main thread), `80A0DF`, `80A0EB`, `80A113`, the boot wait `81E77D`,
  poll routines `81F1EA`/`81D651`, and the gameplay main loop `80960B` are
  registered explicitly in `tools/shadowrun_native.c` on top of the 220
  dependency-pruned safe routines.
- Native glue (`tools/shadowrun_native.c`) provides `sr_native_boot`,
  `sr_native_nmi`, `sr_native_register`; `srrun.c --native` registers them and
  enters the native frame loop.

## 3. Timed interpreter fallback fixes

Unlifted/pruned leaves still run through `recomp_interp_call()` in native mode,
now with timing and semantics aligned to genuine CPU execution:

- Timed handlers (`snes_cpuRead/Write/Idle`) advance PPU/APU cycles per access;
  the interpreter loop checks for scheduler suspension at every opcode boundary.
- The fallback runs at the genuine entry SP using the caller's real return
  frame (no synthetic frame below it). Completion is detected by an actual
  `RTS`/`RTL` returning to the caller's expected PC — not by SP, because the
  script VM switches stacks with `TCS`. This fixed the frame-2,613/2,615
  divergence and removed stack-pointer drift.
- The 20M-op safety cap and WAI/STP abort are disabled in native mode so the
  infinite gameplay main loop can run across frames.
- The legacy DMA-channel snapshot guard is disabled in native mode (NMI is
  serviced externally by the scheduler, so restoring stale DMA/HDMA channel
  state wiped NMI handler `$420C` HDMA enables; fixed the 2-frame HDMA window
  regression at frames 4,346–4,347).

## 4. Verification

- `bash tools/phase9_native.sh` builds `work/gen/game_gen_native.c`,
  `work/gen/gen_regs_native.c`, `build/srrun_native` and verifies the full
  5,800-frame `boot_to_gameplay` run.
- Result: **5,800 / 5,800 same-frame framebuffer matches** (zero mismatches),
  clean exit, native final WRAM checksum `8E6C894D`.
- Early 600-frame parity remains 600/600.
- `build/srhybrid` relinked against the updated runtime retains its timeline
  parity (hybrid path untouched when `--native` is not used).
- Native run uses no `snes_runFrame` and no opcode interception hook; frame
  scheduling, vblank/NMI dispatch, reset init and the main gameplay loop run in
  translated C.

## 5. Remaining work

See `docs/PHASE10.md` for the follow-up that lifted the 5 unsupported routines,
the flat native script VM/continuation code, and the indirect targets; the
verified 5,800-frame timeline now runs with zero interpreter-fallback calls.
Remaining work is broader scenario coverage, PPU/audio parity against bsnes,
and eventual removal of the fallback safety net.
