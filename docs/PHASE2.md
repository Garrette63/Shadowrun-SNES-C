# Phase 2 — Second Reference Core, Cross-Validation, and Deeper Coverage

> **Deprecated runtime path (historical).** This phase uses the emulated
> genuine-CPU reference harnesses (`refrun`/`lrrun`). Those paths are deprecated
> as runtimes and are retained only for reference/baseline tooling. The only
> supported target is the strict native build (`README.md`,
> `docs/PHASE9.md`–`docs/PHASE11.md`).

Scope: add an independent accuracy-focused SNES core, validate the LakeSnes-based harness
against it, expand the scripted scenario into actual gameplay, and refresh the disassembly
with the new coverage.

Status: **complete for this phase.**

- libretro bsnes core built and patched for WRAM/SRAM access.
- Headless `tools/lrrun` runner implemented.
- Cross-core checks: **SRAM state identical on 5,800/5,800 frames**; WRAM byte-level
  differences are only small scratch/stack areas after transitions; title/new-game/menu
  rendering matches. Audio output does **not** match LakeSnes, so bsnes is now the audio
  reference.
- Deeper scenario reaches morgue dialogue, the status/menu screen, movement, and a second
  area; executed coverage grows from 9,052 to **11,169 instruction starts**, and the
  disassembly to **16,298 instructions / 37,454 code bytes**, still byte-identical on rebuild.

## 1. Second core acquisition and build

- Source: `https://github.com/libretro/bsnes` (libretro bsnes), commit `63ee22f`.
- Built with the repo Makefile (`make -j20`) into
  `third_party/bsnes-libretro/bsnes_libretro.so` (about 2.6 MB).
- Local patch: `tools/patches/bsnes-memory-exports.patch`.
  - Exposes WRAM and cartridge SRAM through the standard libretro memory API
    (`retro_get_memory_data` / `retro_get_memory_size`) by adding `sr_wram_*`/`sr_sram_*`
    accessors in `bsnes/sfc/interface/interface.cpp`, exporting them in `link.T`, and calling
    them from the target-libretro layer.
  - No emulation behavior is changed; this is only instrumentation for state comparison.
- The patched core lives under `third_party/` (gitignored); the patch is tracked and applies
  cleanly to a fresh clone.

## 2. Headless runner (`tools/lrrun.c`)

Features:

- Dynamically loads any libretro core with `dlopen`/`dlsym` (no core headers linked).
- Deterministic frame stepping; input script format matches `refrun`
  (`<frame> BUTTON...`, state persists, `-` clears).
- Per-frame hashes of WRAM (128 KiB), SRAM (8 KiB), video (normalized RGBA8888), and audio
  (interleaved int16 samples), written to CSV.
- Frame dumps: WRAM, SRAM, RGBA framebuffer plus dimensions, audio, and core save state.
- Save/load of core states (`--state-save FRAME:PATH`, `--state-load PATH`).
- Deterministic zero-init option (`--no-zero-init` to disable) to align unused
  WRAM/SRAM with LakeSnes's zero-fill; bsnes normally leaves uninitialized memory from its
  entropy/allocator settings.
- Core options pinned for reference behavior: `bsnes_entropy=None`, `bsnes_hotfixes=OFF`,
  `bsnes_dsp_fast=OFF`, no sprite limit off, no run-ahead.

Example:

```sh
./build/lrrun --rom 'Shadowrun (USA).sfc' --frames 5800 \
  --script tests/scripts/boot_to_gameplay.txt --out work/lr_deep \
  --dump-frames 4400,5000,5600,5799
```

## 3. Cross-core validation method

Both runners replay the same ROM and input script. Frames are aligned by `retro_run` /
`snes_runFrame` count (both correspond to one video frame). WRAM/SRAM are compared byte-wise
at selected dump frames; per-frame hashes are compared across the full run. Video is
compared visually at scenario anchors (bsnes outputs 256×224; LakeSnes 512×480 with borders;
their content matches). Audio is compared by sample count, RMS, and zero-lag correlation.

Results:

| Scenario | Frames | SRAM exact | WRAM byte differences | Notes |
| --- | ---: | ---: | --- | --- |
| Boot (no input) | 300 | 300/300 | 4–6 bytes after boot | differ only around `$0128`, `$01FB–01FD`, stack `$1Cxx` |
| Boot → New Game | 3,000 | 3,000/3,000 | mostly 8–22 bytes; transient 1,736 at frame 2000 | frame 2000 is a black transition; differences in scratch/title-load buffers disappear by the title/gameplay anchor |
| Boot → gameplay intro → menu → second area | 5,800 | 5,800/5,800 | 19–52 bytes at sampled frames | visuals match at title, morgue, status menu, and post-intro room |

WRAM hashes are never *globally* identical because the few differing bytes are scratch/stack
locations that are never part of the game state; the comparison tool reports both raw diffs
and diffs excluding `$0100–$01FF`/`$1C00–$1FFF`. SRAM equality every frame is the strong
behavioral equivalence signal.

Representative bsnes captures: `docs/images/bsnes_title.png`,
`docs/images/bsnes_morgue.png`, `docs/images/bsnes_status_menu.png`.

### Pixel comparison

`tools/compare_frames.py` maps the LakeSnes 512×480 dump (224-line image at 2× starting at
row 16) onto the bsnes 256×224 RGBA dump and compares every output pixel:

| Frame | Content | Max channel diff | Pixels within 2 |
| ---: | --- | ---: | ---: |
| 2400 | title screen | 0 | 100% |
| 2999 | morgue / New Game | 0 | 100% |
| 4400 | status/menu screen | 0 | 100% |
| 5000 | movement | 0 | 100% |
| 5600 | movement | 18.2 mean, max 215 | 61.84% |
| 5799 | post-intro room | 0 | 100% |

Frame 5600 is a scheduling offset, not a rendering mismatch: **bsnes frame 5599 matches
LakeSnes frame 5600 exactly** (max channel diff 0). The two cores occasionally emit a frame
boundary one call apart during a transition; state/SRAM remains identical. Comparisons must
therefore allow a ±1-frame search around anchors.

## 4. Audio finding (important for the port)

Both cores emit 1,600 int16 stereo samples per frame at 48 kHz, but the waveforms do not
match. At sampled frames:

| Frame | LakeSnes RMS | bsnes RMS | zero-lag correlation |
| ---: | ---: | ---: | ---: |
| 4400 | 348.8 | 498.1 | 0.019 |
| 5000 | 931.1 | 943.3 | -0.273 |
| 5600 | 1717.5 | 2025.0 | 0.618 |
| 5799 | 1398.7 | 1718.4 | -0.665 |

LakeSnes's README already warns that its DSP/timing is approximate, and the SPC/APU path has
known timing TODOs. The practical conclusion:

- **bsnes is the audio reference**; do not use LakeSnes audio as a parity oracle.
- The C port must use an accurate SPC700 + S-DSP implementation (or a verified accurate core)
  and compare against bsnes audio at state anchors, not LakeSnes.
- Video/state verification can still use LakeSnes for fast tracing, but final visual/audio
  parity must be checked against bsnes (and ultimately with a real-hardware-derived test set
  where possible).

## 5. Deeper scenario and refreshed disassembly

New tracked scenario: `tests/scripts/boot_to_gameplay.txt`.

It skips the intro/title, starts New Game, advances the morgue dialogue, opens and closes the
status/menu screen, and walks through the post-intro room. Captured anchors:

- morgue dialogue ("Ahhh, he's flattened out.", "Oh, oooh my head.")
- status screen with Body/Magic/Strength/Charisma, karma, money, weapon/armor/skills/cyber
- a second room/camera view after movement

Coverage/disassembly with this scenario (`work/phase2_cov`):

- 11,169 executed instruction starts (up from 9,052); still **0 WRAM / non-ROM execution**.
- 16,298 decoded instructions (11,169 trace + 5,129 static), **37,454 code bytes**:
  - window 0: 7,601 instructions / 17,238 code bytes
  - window 1: 8,697 instructions / 20,216 code bytes
- 0 decode conflicts; 0 length-sensitive flag conflicts; trace verification:
  **0 problems**.
- Round-trip rebuild from the refreshed `asm/` tree remains **byte-identical** to the ROM
  (SHA-256 `e6bc0a595d5c7c4bc0bbb61ffe35a70288a77eb78544ed74682d489a9e6f07f4`).
- New report: `docs/PHASE2_report.json`.

## 6. New/changed artifacts

| Path | Description |
| --- | --- |
| `tools/lrrun.c` | Headless libretro frontend: deterministic frames, input scripts, memory/video/audio hashes, dumps, states. |
| `tools/compare_cores.py` | Cross-core CSV and dump comparison (SRAM/WRAM diffs, audio RMS/correlation). |
| `tools/compare_frames.py` | LakeSnes-vs-bsnes normalized pixel comparison (512×480 → 256×224 mapping). |
| `tools/rgba2png.py` | RGBA framebuffer → PNG converter for libretro dumps. |
| `tools/patches/bsnes-memory-exports.patch` | Local bsnes patch for WRAM/SRAM accessors; verified to apply to a fresh clone. |
| `tools/phase2.sh` | End-to-end Phase 2 pipeline (build core if absent, run both cores, compare, disassemble, rebuild, verify). |
| `tests/scripts/boot_to_gameplay.txt` | Deeper deterministic scenario (title → New Game → dialogue → menu → movement). |
| `docs/PHASE2_report.json` | Refreshed disassembly report. |
| `docs/images/bsnes_title.png`, `bsnes_morgue.png`, `bsnes_status_menu.png` | bsnes reference captures. |

`asm/` and `asm/symbols.txt` are regenerated from the Phase 2 scenario; the Phase 1 report is
retained as a historical snapshot.

## 7. Limitations and next steps

1. **Audio parity tooling** needs a state-anchored comparison (compare SPC/DSP state and
   waveform over aligned windows). Treat bsnes audio as gold; consider embedding a
   bsnes-class S-DSP in the C port or verifying a chosen audio core against it.
2. **Transient cross-core differences** (notably around title-screen transition frame 2000)
   are confined to PPU/DMA/scratch buffers and vanish by the gameplay anchors. Keep them in
   the differential test suite so regressions are visible.
3. **Coverage is still incomplete**: 11,169 executed starts / ~37 KB decoded out of the 64 KB
   engine window. Add scenarios for combat, shops, dialogue branches, map exits and menu
   actions; seed pointer tables for indirect call/jump targets.
4. **WRAM hashes cannot be compared naively**: use byte dumps and exclude stack/scratch
   (`$0100–$01FF`, `$1C00–$1FFF`), or compare game-state regions. SRAM equality is currently
   the strongest whole-run equivalence signal.
5. **Second core is instrumentation-patched**; keep the core build reproducible from the
   tracked patch and document that states are core-specific and not interchangeable.

## 8. Reproduce

```sh
# one-time core build (phase2.sh does this automatically if the .so is missing)
cd third_party
git clone --depth 1 https://github.com/libretro/bsnes.git bsnes-libretro
cd bsnes-libretro
git apply ../../tools/patches/bsnes-memory-exports.patch
make -j"$(nproc)"
cd ../..

make -C tools
bash tools/phase2.sh
```

`tools/phase2.sh` runs the 5,800-frame scenario on both cores, prints the cross-core
comparison, regenerates `asm/` and `docs/PHASE2_report.json`, proves the byte-identical
rebuild, and verifies the disassembly against trace windows.

