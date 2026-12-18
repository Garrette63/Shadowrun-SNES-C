# Phase 0 Audit — Shadowrun (USA), SNES

> **Deprecated runtime path (historical).** This phase documents the emulated
> genuine-CPU reference harness. That harness is deprecated as a runtime and is
> retained only for reference/baseline tooling. The only supported target is the
> strict native build (`README.md`, `docs/PHASE9.md`–`docs/PHASE11.md`).

Scope: validate the ROM, stand up a deterministic headless reference harness, and gather
the evidence needed before committing to the C-port pipeline. No game code has been
translated yet.

## 1. Bottom line

- **ROM verified.** 1 MiB, no copier header, LoROM + FastROM, 8 KiB battery SRAM, no
  coprocessor. Internal header checksum recomputes correctly (`$F834`).
- **A deterministic headless harness is working** (`tools/refrun.c` on a vendored
  LakeSnes core) with per-frame state hashing, input scripts, save states, instruction
  tracing, bus-write logging and screenshot/state dumps.
- **Full boot → title → New Game is reachable by scripted input**, rendering and audio
  both active. Screenshots are in `docs/images/`.
- **Fresh-run determinism is byte-identical**, and save-state resume is now exact across
  every hashed region (work RAM, VRAM/CGRAM/OAM, ARAM, framebuffer, audio samples, SRAM,
  cycle count) after fixing two small LakeSnes save-state omissions locally.
- **Preliminary structural map:** all executed CPU code observed so far lives in the first
  64 KiB of ROM (LoROM banks `$00/$01`, fast mirrors `$80/$81`); the sound driver is a
  2888-byte SPC700 image uploaded to ARAM `$0200–$0D47` at frames 24–28.
- **Caveat:** LakeSnes is explicitly not a cycle-accurate PPU (per-scanline rendering).
  It is fine as the fast, deterministic Phase 0/1 harness; a second accurate core
  (bsnes/ares/Mesen2-class) must be added as a gold reference before pixel-exact
  claims in later phases.

## 2. ROM identity

File: `Shadowrun (USA).sfc` (not committed; `.gitignore` excludes `*.sfc`).

| Property | Value |
| --- | --- |
| Size | 1,048,576 bytes (0x100000, exact power of two, no 512-byte copier header) |
| MD5 | `694be8df403ee59225c4b6b53c30fb7b` |
| SHA-1 | `b04afb21c94dab5c8b982d0c133898dd5ec1d104` |
| SHA-256 | `e6bc0a595d5c7c4bc0bbb61ffe35a70288a77eb78544ed74682d489a9e6f07f4` |
| CRC32 | `3F34DFF0` |
| Title (0x7FC0) | `SHADOWRUN` |
| Map mode (0x7FD5) | `0x30` → LoROM, FastROM |
| Cart type (0x7FD6) | `0x02` → ROM + RAM + battery |
| ROM size exp (0x7FD7) | `0x0A` → 1024 KiB |
| SRAM size exp (0x7FD8) | `0x03` → 8 KiB |
| Region (0x7FD9) | `0x01` → USA / NTSC |
| Maker code / version | `0xC5` / `0x00` |
| Checksum / complement | `0xF834` / `0x07CB` (`xor = 0xFFFF`) |
| Recomputed checksum | `0xF834` — **matches the header** |

Vectors in the header (LoROM, bank 0):

- Reset `$FFFC` → `$E34C` (confirmed as the first executed address: `00:E34C`, opcode `78` SEI)
- IRQ native `$FFEA` → `$C0E2` (confirmed in traces as the interrupt entry used during active frames)
- NMI native/emulation `$FFE6`/`$FFFA` → `$F27D` (not observed in sampled traces; the game appears to use the IRQ path observed at `$00:C0E2`)
- `$FFE0`/`$FFE2` COP/BRK native = `$FFFF`; most unused vectors = `$F27D`; emulation IRQ/BRK `$FFFE` → `$F27D`

## 3. Tooling built in this repo

Scratch state and dumps go to `work/`; vendored emulator is in `third_party/` (both
gitignored). Tracked tooling:

| Path | Purpose |
| --- | --- |
| `tools/refrun.c` | Headless deterministic runner: frame stepping, input scripts, CSV per-frame FNV-1a hashes, binary trace and write logs, dumps (WRAM/VRAM/CGRAM/OAM/ARAM/framebuffer/audio/SRAM/state), save/load state. |
| `tools/Makefile` | Builds `build/refrun` from `refrun.c` + vendored LakeSnes C core (no SDL needed). |
| `tools/fb2png.py` | Converts 512×480 ARGB framebuffer dumps to PNG (stdlib only). |
| `tools/analyze_trace.py` | Parses trace/write logs: banks executed, hot addresses, JSR/JSL/JMP targets, hardware-register and APU-port write summary. |
| `tools/patches/lakesnes-trace-hooks.patch` | Local modifications to the vendored LakeSnes fork (`dinkc64/LakeSnes` @ `048a0d7`): CPU instruction trace hook, bus-write hook, `snes_rebuildAccessTime()`, and DSP resample-state serialization (see §5). |

Harness invocation example:

```sh
cd tools && make
./build/refrun --rom '../Shadowrun (USA).sfc' --frames 300 --out ../work/phase0 \
  --dump-frames 30,90,180,270
```

Script format for inputs (`frame BUTTON [BUTTON...]`, state persists until changed):

```text
1500 START     # skip the intro text crawl
1502 -
1950 START     # skip the city intro
1952 -
2300 DOWN
2310 UP
2400 START     # select START NEW GAME (START is confirm on this menu)
```

Button names: `B Y SELECT START UP DOWN LEFT RIGHT A X L R` (SNES serial order, matching LakeSnes bit indices).

## 4. Scripted progression and screenshots

Running the script above (no input in the first 1500 frames) produced:

| Frame | Milestone | Screenshot |
| --- | --- | --- |
| ~30–360 | Copyright text, FASA / Data East / Beam Software logo screens | `docs/images/boot_copyright.png`, `boot_publishers.png` |
| ~637 | First non-silent audio buffers (music starts) | — |
| ~720–1500 | Intro text crawl ("THE YEAR IS 2050 …") | `docs/images/intro_text.png` |
| 1500+ | START skips text seek; animated city skyline intro | `docs/images/intro_city.png` |
| 1950+ | START skips city; title screen by ~2100 (static, music playing) | `docs/images/title_screen.png` |
| 2400 | START selects highlighted menu item; New Game loads, morgue scene rendered by 2999 | `docs/images/newgame_morgue.png` |

Input observations: DOWN/UP moved the title cursor; `A` alone did not select the menu item;
`START` selected "START NEW GAME". The title screen is stable for 1000+ frames, which makes
it a convenient state anchor for later differential tests.

## 5. Determinism results (the test-anchor foundation)

All comparisons hash every region per frame: WRAM (128 KiB), VRAM, CGRAM, OAM, ARAM,
512×480 framebuffer, 800 stereo audio samples/frame (48 kHz), 8 KiB SRAM, plus cycle count.

1. **Fresh rerun:** two separate 300-frame runs with identical inputs produced
   **byte-identical `frames.csv` and coverage maps** (`cmp` clean).
2. **Save-state roundtrip:** save → load → save is byte-identical (`state150.bin`).
3. **Save-state resume, boot scene:** save at frame 150, reload, run frames 151–299.
   Initially **all 149 frames mismatched** with a 2-cycle drift accumulating per frame.
   Root cause: LakeSnes stores the fast-ROM access-time table in a process-global
   `access_time` array derived from `snes->fastMem`; it is not part of the save state, so a
   loaded state ran with slow-ROM access times while the continued run used FastROM.
   Fixed by local `snes_rebuildAccessTime()` called after load. Result: **0 mismatches**
   over frames 151–299 (all columns).
4. **Save-state resume, gameplay with music:** save at frame 2900 (morgue scene, audio
   active), reload, run frames 2901–2959. After the FastROM fix, all game state matched but
   one frame's audio hash differed. Root cause: LakeSnes does not serialize the DSP output
   resampling ring buffer/boundaries (`sampleBuffer`, `sampleOffset`, `sampleCount`,
   `lastFrameBoundary`). Extended `dsp_handleState()` locally to include them. Result:
   **0 mismatches** over frames 2901–2959, including audio.

Practical consequences:

- Save states are now valid exact test anchors for differential testing (with our patched
  core; state files are not compatible with unpatched LakeSnes).
- Determinism is per-binary; keep the harness build compiler/flags fixed for a test suite
  (audio resampling uses floating point).

## 6. Preliminary memory map and structure (trace evidence)

Coverage from the scripted run to the morgue scene (2960 frames):

- **9,040 unique instruction-start offsets**, all in **ROM file offsets 0x0000–0xFFFF**
  (first 64 KiB = LoROM banks `$00`/`$01`, executed via fast mirrors `$80`/`$81`):
  - bank window 0 (`$00`/`$80`, file `0x00000–0x07FFF`): 3,536 offsets
  - bank window 1 (`$01`/`$81`, file `0x08000–0x0FFFF`): 5,504 offsets
- No instruction execution from WRAM (`$7E/$7F`) or from ROM banks above the first 64 KiB
  was observed in any sampled trace window. The remaining ~960 KiB is therefore
  data/scripts/graphics/audio data unless later states prove otherwise (confirm in Phase 1).
- Interrupt/entry points observed: reset `00:E34C`; IRQ handler `00:C0E2` runs on active
  frames (2,628 hits through frame 2960); NMI vector `00:F27D` had 0 hits in sampled runs.
- Example structure from the 2-frame gameplay trace (frames 2950–2951, 25,938 instructions):
  hot wait loop at `81:B061/B065`; pointer dispatch via `JMP (abs,x)` at `80:F35A` (192×)
  and `JMP (abs)` at `80:F4F9` (36×); 45 distinct JSR/JSL targets in two frames. Code is
  table-driven and pointer-heavy — the interpreter fallback for unresolved computed jumps
  will matter.
- **SPC700 audio driver:** uploaded during frames 24–28 from CPU routine
  `81:EF7C–81:EFE0`:
  - initial handshake writes to `$2140–$2143` (incl. `$2141=BC`, `$2142=00`, `$2143=02`, `$2140=CC`)
  - 2888-byte block transferred to **ARAM `$0200–$0D47`** via index/data writes to
    `$2140`/`$2141` (2886–2888 writes each; a separate path at `81:EFD4/EFD7` sends
    `$2142/$2143`)
  - ARAM `$0000` holds little-endian word `$0200` (driver entry pointer); zero-page
    variables at `$0014–$0101` and `$01EA–$01EF`; rest of ARAM zero
  - after upload, command/handshake writes around frame 28 (`81:EFD4–81:EFE0`); audio
    output becomes non-silent at frame 637
- **Hardware usage seen in logs:** PPU/B-bus (`$2100`–`$2133`, including `$2122` CGRAM
  uploads and per-frame `$2100/$2102–04/$210D–10/$2121/$212C–E`), CPU/IO
  (`$4200` NMITIMEN, `$4201`, `$4202/03` multiply, `$420B/0C` DMA enable, `$420D` MEMSEL),
  and DMA/HDMA channel registers (`$43xx`; gameplay frames touch `$4322…$4346`). HDMA/raster
  timing is exercised from the first playable screen, confirming the need for
  cycle-cost-accurate translation and bus/HDMA scheduling in the port harness.


## 7. Risks and follow-ups (Phase 1 inputs)

1. **Accuracy of reference core.** LakeSnes README states it is not fully accurate (PPU
   renders per scanline; mid-scanline effects unsupported). Add a second gold reference
   (bsnes/ares/Mesen2-class) for pixel/audio cross-checks; use LakeSnes for speed + tracing.
2. **Coverage instrumentation gaps.** Current coverage only records ROM-mirrored
   instruction starts. Extend to full 24-bit executed-address coverage (verify no WRAM code)
   and add an SPC700 trace hook for driver analysis.
3. **Static disassembly + round-trip build** is the next deliverable: per-bank disassembly,
   code/data split guided by trace coverage, and a byte-identical reassembly check.
4. **Test scenarios:** pin states (title screen ~2400; new-game morgue ~2999) and build a
   reusable input-script/scenario library so tests do not depend on long boot runs.
5. **State compatibility:** our modified LakeSnes state format is repo-local only; document
   it as such and regenerate states with the committed tools.

## 8. Reproduce the Phase 0 artifacts

```sh
cd tools && make
cd ..
# determinism reruns
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 300 --out work/phase0_a
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 300 --out work/phase0_a_rerun
cmp work/phase0_a/frames.csv work/phase0_a_rerun/frames.csv
# scripted boot -> new game (script shown in section 3)
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 3000 --out work/phase0_f \
  --script work/script_f.txt --dump-frames 2999
# boot trace + write log (frames 0-3)
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 4 --out work/trace_boot \
  --trace work/trace_boot/trace.bin --trace-frames 4 \
  --writes work/trace_boot/writes.bin --writes-frames 4
python3 tools/analyze_trace.py --rom 'Shadowrun (USA).sfc' \
  --trace work/trace_boot/trace.bin --writes work/trace_boot/writes.bin
# save-state resume check
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 300 --out work/phase0_state_ref \
  --state-save 150:work/state150.bin
./build/refrun --rom 'Shadowrun (USA).sfc' --frames 149 --frame-offset 151 \
  --state-load work/state150.bin --out work/phase0_state_resume
```

Note: the input scripts live under gitignored `work/`; their contents are embedded in
section 3 and should be moved into a tracked `tests/` directory in Phase 1.

## 9. Tooling dependency note

- `third_party/lakesnes` was cloned from `https://github.com/dinkc64/LakeSnes` at commit
  `048a0d7` (the maintained fork of `angelo-wf/LakeSnes`) and patched only via
  `tools/patches/lakesnes-trace-hooks.patch` (apply with `git apply` on a fresh clone).
- Build requirements on this machine: `gcc` (GCC 16.2.1), GNU make, Python 3.14 (stdlib only),
  `-lm` for the CX4 math in the vendored core. No SDL, no network, no root required at
  run time once the tooling and ROM are present.

