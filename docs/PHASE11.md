# Phase 11 — Static Closure, Broader Scenarios, and Verification Hardening

> **Save-state note:** Phase 12 replaces the raw C-stack/ucontext native context
> described in section 8 with a portable symbolic format; see
> `docs/PHASE12.md`. The rest of this phase's results remain valid.

Scope: close the remaining native call graph, widen scenario coverage, verify
native mode has no interpreter path, and audit audio/PPU parity against bsnes.

## 1. Strict native-only dispatch

- `func_table_dispatch()` has a dedicated native-mode path: every call must
  resolve to a registered native function; a miss prints the 24-bit address and
  aborts instead of interpreting.
- `recomp_interp_call()` also aborts if entered while native mode is active, so
  genuine 65816 execution cannot run inside the native frame driver.
- Hybrid mode (`not --native`) and the emulated genuine-CPU runtime are
  deprecated: they are kept only for historical/reference comparisons and
  receive no new work. The strict native build is the only supported target.

## 2. Full script command table and static call closure

- `tools/add_script_commands.py` seeds all 219 bank-`$82` script command table
  entries (`$82:D604`) into the native routine list.
- `tools/close_native_targets.py` scans generated native code for literal
  `func_table_call*` targets and appends missing callees; the pipeline iterates
  generation + closure to a fixed point.
- `tools/close_indirect_targets.py` closes 16-bit `JMP (abs,X)` jump tables
  (`$80B070`, `$80B0B3`, `$80ECF8`, …), adding targets such as `$80B052`,
  `$80B08A`, and the `$80E5xx`/`$80E6xx`/`$80E7xx`/`$80E8xx` handlers that
  direct-call closure cannot see (fixes the native-mode crash when leaving the
  first area).
- `tools/close_nmi_targets.py` seeds NMI/animation handlers installed from
  `$81EBD7` setup streams (`$81DC69`, `$81D436`, `$81BE80`, `$81DECF`, …).
  These are selected at runtime via `JML [$006E]`, not direct call targets; the
  missing `$81DC69` handler otherwise aborted during the full intro movie
  (fast-forwarding just reaches it sooner).
- Final closure result:
  - 657 listed addresses;
  - 606 autogen-lifted routines plus 51 handled by the flat native generator;
  - 791 script-VM instructions plus `$80B8AF`, `$80C43E`, `$80D156`, `$808691`.
- `$808691` has a loop reaching `STA long,X` under both M=8 and M=16, so it is
  emitted by a state-keyed CFG lifter (`decode_stateful` / `emit_stateful`) with
  one native block per `(PC, M, X, PHP)` state.
- `$80D156` uses `BRK #$00`; since the native BRK/IRQ vector target is `RTI`,
  its BRK push/RTI restore sequence is emitted natively with exact timing.

## 3. Scenario suite

`tools/phase9_native.sh` now profiles every scenario on the genuine reference
path, merges direct+indirect targets, applies script-command seeding and static
closure, builds strict native, and compares every frame:

| Scenario | Frames | Strict native matches | Fallback |
|---|---:|---:|---:|
| `boot_to_gameplay` | 5,800 | 5,800/5,800 | 0 |
| `boot_to_newgame` | 3,000 | 3,000/3,000 | 0 |
| `title_cursor_down` | 2,400 | 2,400/2,400 | 0 |
| `gameplay_extended` | 10,000 | 10,000/10,000 | 0 |
| `gameplay_fuzz2` | 14,000 | 14,000/14,000 | 0 |

- New deterministic scenario: `tests/scripts/gameplay_fuzz2.txt` (different RNG
  seed, 14,000 frames).

## 4. Native launcher

- `tools/play_native.sh` launches `build/srrun_native --frames 0 --native` with the
  same keyboard/gamepad mapping as `play.sh`.
- Startup launcher screen (`src/launcher_screen.c`, embedded 5x7 bitmap font,
  dependency-free SDL2 drawing) now appears in a normal window before the game:
  - **Start Game** applies the selected game display options and enters the game;
  - pressing **Escape** in-game opens the same screen as a translucent pause
    menu over the still-visible game frame (Enter/Space or Escape resumes;
    Quit exits). Setting changes — display mode, window scale, aspect ratio,
    and filter — are applied live to the paused game behind the menu instead
    of waiting for resume;
  - **Aspect Ratio** defaults to **8:7 NATIVE** (the SNES pixel aspect, so
    256x224 presents at roughly 292x224), with **4:3 TV** and **STRETCH**
    choices. Corrected modes letterbox or pillarbox the remainder, and mouse
    coordinates follow the displayed picture;
  - **Options** — game display mode (Borderless Fullscreen default, Fullscreen,
    Windowed), game window scale (1×–6×), aspect ratio, texture filter
    (Nearest/Linear), **Show FPS**, and **Game Speed** with clickable
    **1X / 2X / 3X** tiers (also **F1 / F2 / F3** globally); the bottom-right
    of the output window shows the speed badge and, when enabled, FPS above
    it. The startup launcher stays a normal window, while the pause menu
    remains in the game's current window;
  - **Controls** — keyboard/gamepad/save-state/screenshot key reference;
  - **Save Game / Load Game** (pause menu; **Load Game** is also available on
    the startup launcher) — ten slots with timestamps and a screenshot preview
    of the saved game screen; see section 8;
  - **About** — native port/audio/backend information;
  - **Quit** exits cleanly.
  - supports keyboard (arrows/WASD, Enter/Space, Esc), mouse hover/click, and
    gamepad (D-pad/left stick, A confirm, B back, Start play).
  - headless/scripted runs (`--headless`, `SMK_SCRIPT`, `SMK_NO_LAUNCHER`) skip
    it automatically; `--no-launcher` skips it in windowed runs.
  - Game display options (display mode, window scale, aspect ratio, filter,
    Show FPS) persist between launches in `smk_config.ini` in the working
    directory (alongside the existing ImGui overlay settings/bindings). Game
    speed is session-only and resets to 1X on start/restart and on save-state
    load.
- Desktop shortcut: `~/Desktop/Shadowrun Native.desktop`.
- Application-menu entry: `~/.local/share/applications/shadowrun-native.desktop`.
- Window/audio platform smoke test with dummy SDL drivers ran 180 frames and
  exited cleanly.

## 5. Logging and crash reports

- Lightweight logging lives in `third_party/snesrecomp/src/log.c` and is
  initialised before argument parsing / engine startup.
- Messages are appended to `shadowrun.log` in the working directory with
  timestamps, level, source location, and message. Warnings and errors are
  also mirrored to stderr.
- Fatal signals (`SIGSEGV`, `SIGABRT`, `SIGBUS`, `SIGFPE`, `SIGILL`) append a
  `CRASH` record with the fault address and a native backtrace to the log and
  stderr before re-raising the signal (preserving exit status/core dumps).
- `SR_LOG_INFO/WARN/ERROR/FATAL` macros are used across startup, ROM loading,
  save-state errors, SDL setup, config save failures, and strict-native
  dispatch failures. `SR_LOG_FATAL` logs and aborts.
- Environment overrides:
  - `SHADOWRUN_LOG_FILE=path` (or `SMK_LOG_FILE`) changes the log path.
  - `SHADOWRUN_LOG_LEVEL=trace|debug|info|warn|error|fatal` changes verbosity
    (default `info`).
  - `SHADOWRUN_LOG_CONSOLE=1` mirrors all levels to stderr.

## 6. Audio / PPU verification status

- PPU (vs LakeSnes genuine reference): all five scenarios match framebuffers
  frame-for-frame; `boot_to_gameplay` native 5,800/5,800.
- PPU (vs bsnes anchors from Phase 2):
  - frame 4,400: 256×224 pixel match 100.00%;
  - frame 5,000: 100.00%;
  - frame 5,799: 100.00%;
  - frame 5,600: 61.84%, explained by the known one-frame scheduling offset
    (bsnes frame 5,599 matches).
  - SRAM hashes identical 5,800/5,800; WRAM differs only in known scratch/side
    effect ranges documented in Phase 2.
- Native audio capture API: `snesrecomp_get_audio_samples()`; selective frame
  dump via `srrun --audio-dir DIR` and `SNESRECOMP_AUDIO_FRAMES=...`.
- Per-instruction CPU/PPU cycle accounting (strict native driver):
  - reset entry consumes the genuine 54 master cycles before `$00E34C`;
  - GPDMA is armed/executed on the next instruction's fetch/idle bus events,
    matching LakeSnes's 2-step DMA state machine and sync alignment;
  - NMI/IRQ servicing uses the genuine `intWanted` latch at each instruction's
    check point (data/ALU reads & writes, RMW read-idle-check-write order,
    16-bit low/high splits, stack push/pull splits, immediate operand splits,
    branches, JSR/JSL return pushes, JMP/JML pointer checks);
  - each instruction is charged as individual opcode/operand fetch accesses and
    6-cycle idles (RTS/RTL/RTI stack pulls also match their real access order),
    and MVN/MVP check interrupts per byte;
  - APU catch-up uses the exact rational master ratio `1,025,280 / 21,477,272`
    (reduced by gcd 8) in a fixed-point accumulator, independent of call
    chunking;
  - `boot_to_gameplay` framebuffers remain 5,800/5,800 exact; master-cycle
    totals now match the corrected genuine reference on 4,437/5,800 frames,
    with the remaining frames differing only by small APU-port handshake poll
    phase shifts (typically ≤±34 cycles) while visuals stay identical.
- Native audio backend was moved off LakeSnes's approximate DSP:
  - `third_party/snesrecomp/src/bsnes_dsp_wrap.cpp` integrates bsnes's
    `SPC_DSP` (Gaussian interpolation, cubic stream resampler config) behind
    the LakeSnes DSP API; `ext/LakeSnes/snes/dsp.c` now owns only the sample
    ring and state serialization;
  - the APU clock was corrected from the 60-Hz-derived
    `21,442,080 Hz` ratio (0.16% fast) to the real `21,477,272 Hz` master clock;
  - `dsp_getSamples()` performs continuous cubic resampling over the exact
    per-frame DSP sample span (~533.125 samples/frame), removing the old fixed
    534-sample overlap/skip artifact.
- Native audio vs genuine LakeSnes reference (before applying the intentional
  clock/DSP correction) was **byte-identical** at frames 4,400 / 5,000 / 5,600
  / 5,799 after the cycle fixes; that bit-exact result validated the cycle
  accounting. After correcting the APU clock and using SPC_DSP, LakeSnes is no
  longer the audio oracle.
- Native audio vs bsnes anchors (`work/lr_deep`, resampled to 48 kHz and
  lag-aligned for libretro's resampler/buffer latency):
  - frame 4,400: correlation 0.985, best lag -301 samples, RMS 385 vs 498;
  - frame 5,000: correlation 0.960, best lag -288 samples, RMS 1032 vs 943;
  - frame 5,600: correlation 0.893, best lag -290 samples, RMS 1922 vs 2025;
  - frame 5,799: correlation 0.922, best lag +3 samples, RMS 1813 vs 1718.
  - This replaces the pre-fix LakeSnes-vs-bsnes correlation range (~-0.3 to
    +0.65) with strong lag-aligned waveform agreement; exact bit parity remains
    limited by bsnes/lrrun's resampler + audio-buffer alignment and minor
    SPC-700 cycle-timing differences.
- Regression gates after these changes:
  - `REPROFILE=1 bash tools/phase9_native.sh` (strict native, corrected
    baselines): passed all five scenarios, zero fallback;
  - hybrid gate (`bash tools/phase3.sh`, deprecated runtime path): passed;
  - explicit hybrid `boot_to_gameplay` framebuffer comparison: 5,800/5,800.

## 7. Remaining work

1. ~~Tighten per-instruction cycles and re-evaluate APU phase~~ — completed
   (exact event cadence + rational APU clock; small APU-port poll phase jitter
   remains on some frames but framebuffer/audio parity holds).
2. ~~Replace/verify audio against bsnes levels (S-DSP accuracy)~~ — completed
   with bsnes SPC_DSP + corrected APU clock + continuous cubic resampling;
   lag-aligned bsnes correlation is now 0.89–0.99 across anchors. Optional
   follow-up: match bsnes's exact 48 kHz resampler/buffer behavior for bit-level
   output parity.
3. Expand scenarios to explicitly cover shops, combat, soft reset, and late-game
   maps; add lockstep/state dumps at those anchors.
4. Human windowed/audio playtest on a real display. The hybrid path and its
   `tools/phase3.sh` gate are deprecated; the strict native multi-scenario run
   in `tools/phase9_native.sh` is the only regression gate.

## 8. Save/load slots

- The Escape pause menu has **Save Game** and **Load Game** entries (the
  startup launcher also offers **Load Game**). Each opens a browser with 10
  slots (`savestates/slot_01..10`):
  - each row shows `SLOT NN` plus its save timestamp, or `EMPTY`;
  - the right panel shows the slot's screenshot thumbnail, reloaded after a
    save and whenever selection changes;
  - Enter/Space/A saves to or loads the selected slot; Esc/B returns to the
    pause menu; mouse hover/click works; a failed save/load leaves the menu
    open with an error notice.
- Each save writes three files in `savestates/`:
  - `slot_NN.state` — container with a LakeSnes hardware snapshot plus a
    strict-native execution-context snapshot;
  - `slot_NN.png` — full-resolution screenshot of the current game screen
    (active PPU frame, same crop/conversion as `F12`/headless screenshots);
  - `slot_NN_thumb.bmp` — small thumbnail used by the menu preview.
- Native save/load correctness:
  - `recomp_native_context_save/load` in `src/recomp_interp.c` stores portable
    architectural 65816 CPU state plus symbolic continuation frames for the
    main/NMI logical threads; no host C stack or `ucontext_t` data is saved.
  - Lifted routines are emitted as resumable bodies (`tools/stackless_codegen.py`)
    with per-instruction resume labels and switches. Native calls keep fast C
    calls but push symbolic frames `{caller context, continuation PC, caller
    stack-pop size}`. A frame-boundary tick `longjmp`s to the scheduler, which
    records the exact instruction PC and continuation stack.
  - Contexts are stable SNES entry addresses (or VM helper context ids), so a
    slot made by one rebuild loads in a differently linked build of the same
    ROM. Legacy version-specific slots (raw C stack/ucontext, format v1) are
    rejected explicitly.
  - On load, hardware state is restored first, then the native contexts; the
    next frame resumes at the exact saved instruction. No interpreter fallback
    is used.
  - F5/F8 are quick aliases for saving/loading slot 1.
- CLI helpers for reproducing a saved area headlessly:

```bash
# Save slot 3 at frame 3600 of a scripted run, then continue
SNESRECOMP_PAD_SCRIPT="$(python3 tools/refscript_to_padenv.py tests/scripts/boot_to_gameplay.txt)" \
  ./build/srrun_native --headless --rom "Shadowrun (USA).sfc" --frames 3700 \
  --native --save-slot 3 --save-frame 3600

# Load slot 3 in a fresh process (append --frames 0 to play interactively)
./build/srrun_native --rom "Shadowrun (USA).sfc" --native --load-slot 3 \
  --frames 0
```

  `--load-slot N` skips the launcher and resumes directly from
  `savestates/slot_NN.state`; `--save-slot N --save-frame F` saves at the start
  of frame `F` (state is captured after frame `F-1`).
- Verification (same build):
  - cross-process load at frame 500: 100/100 framebuffer hashes match the
    un-interrupted reference frames 500–599;
  - cross-process load in the morgue/dialogue area at frame 3600: 100/100
    framebuffer hashes match reference frames 3600–3699;
  - in-process save → run 100 frames → load → run 100 frames: 100/100 match;
  - load slot 1 → run 50 frames → save slot 2 → load slot 2 in a fresh
    process: 50/50 match.
