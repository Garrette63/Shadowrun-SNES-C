# Phase 1 — Trace-Instrumented Static Disassembly and Byte-Identical Rebuild

> **Deprecated runtime path (historical).** This phase uses the emulated
> genuine-CPU reference harness. That path is deprecated as a runtime and is
> retained only for reference/analysis tooling. The only supported target is the
> strict native build (`README.md`, `docs/PHASE9.md`–`docs/PHASE11.md`).

Scope: extend the Phase 0 harness, generate a trace-guided 65816 disassembly of the
currently reachable engine code, rebuild the ROM from that disassembly, and verify the
result against reference execution traces.

Status: **all Phase 1 checks pass.**

> Phase 2 note: the top-level `asm/` tree is now regenerated from a deeper gameplay
> scenario (see `docs/PHASE2.md`); this document describes the Phase 1 baseline, whose
> sources are written to `work/phase1/asm` by `tools/phase1.sh`.

- Round-trip rebuild is **byte-identical** to the reference ROM.
- Disassembly decodes **15,200 instructions / 34,834 code bytes** with **0 decode conflicts**.
- **407,512 executed instructions** across trace windows verified with **0 mismatches**.

## 1. What was added

### Harness (`tools/refrun.c`, LakeSnes patch)

- Extended per-ROM-offset coverage (`coverage_ext.bin`) records first-frame/hit counts,
  the opcode byte, the first CPU bank, and OR/AND masks of the CPU flags seen at each
  instruction start. The M/X bits let the disassembler pick the correct 8- vs 16-bit
  immediate widths for every executed instruction.
- Non-ROM execution tracking (`coverage_wram.bin` plus summary counters) to prove whether the
  game ever executes from WRAM or other non-ROM regions.
- SPC700 instruction coverage (`spc_coverage.bin`) via a new `spc_trace_hook` in the vendored
  core (per-ARAM-offset first frame/hits).
- Backward-compatible defaults: the old `coverage_first.bin` / `coverage_hits.bin` remain and
  all emulation behavior/frame hashes are unchanged.

### Disassembly / rebuild tooling

| Path | Purpose |
| --- | --- |
| `tools/opcodes65816.py` | Full 256-entry 65816 opcode table: mnemonic, addressing mode, M/X-dependent immediate lengths, reverse mnemonic lookup. |
| `tools/disasm65816.py` | Trace-seeded decoder + M/X-aware recursive-descent static expansion; emits per-bank assembly, symbol list, and JSON report. |
| `tools/assemble65816.py` | Custom assembler for the emitted syntax (`lda.b/lda.w` immediates, `.byte`, `.bank`, `.org`, labels); produces a ROM image and compares byte-for-byte to the reference. |
| `tools/verify_trace.py` | Re-executes the disassembly against recorded traces: checks opcode identity, instruction length, fallthrough, branch targets, call/jump targets, and M/X agreement for implicits. |
| `tools/phase1.sh` | End-to-end reproducible pipeline: scenario run → coverage → disassembly → rebuild → trace verification. |
| `tests/scripts/boot_to_newgame.txt` | Deterministic input script: skip intro text, skip city intro, move title cursor, select New Game. |
| `asm/` | Generated assembly for all 32 LoROM banks (`bank_00.asm`…`bank_1F.asm`), plus `asm/symbols.txt`. |
| `docs/PHASE1_report.json` | Disassembly report: counts, bank stats, vector entries, conflict details. |

## 2. Coverage results (scripted run to New Game, 3000 frames)

From `tools/phase1.sh` → `work/phase1_cov`:

- **9,052 unique executed instruction starts**, all in ROM file offsets `0x00000–0x0FFFF`
  (LoROM windows 0 and 1: canonical CPU banks `$80`/`$81`, mirrors `$00`/`$01`).
  - window 0 (`$80`): 3,548 starts
  - window 1 (`$81`): 5,504 starts
- **WRAM execution: 0 instructions. Other non-ROM execution: 0 instructions.**
  This removes the main Phase 0 uncertainty: the engine does not execute overlays from RAM.
- **SPC700 coverage: 1,102 unique executed ARAM offsets** for the uploaded sound driver
  (a useful base for Phase 2 audio analysis; no SPC disassembly yet).
- The remaining ~960 KiB of ROM is therefore data/graphics/scripts/audio samples unless a
  later scenario proves otherwise.

## 3. Disassembly methodology

1. **Trace-seeded decode.** Every executed instruction start is decoded using its recorded
   M/X flag state and opcode byte. Operand bytes are claimed so another start cannot overlap.
2. **Static recursive-descent expansion.** Successors are followed for branches (both paths),
   `JSR/JSL` (target + return continuation), direct `JMP/JML` (target), `BRA/BRL`, and plain
   fallthrough. Traversal stops at `RTS/RTL/RTI`, `STP/WAI`, `BRK/COP/WDM`, `PLP`, `XCE`, and
   indirect jumps/calls whose targets are data-dependent.
3. **M/X flag propagation.** `REP`/`SEP` update the tracked widths along static edges. If an
   instruction was observed executing with *varying* M/X flags (shared entry points,
   save/restore helpers), static expansion does **not** guess successors through it; trace
   coverage seeds those paths instead.
4. **Data fallback.** Every byte not covered by a decoded instruction is emitted as `.byte`,
   so the rebuild is exact regardless of code/data boundaries not yet discovered.

## 4. Disassembly results

- **15,200 instructions** decoded:
  - 9,052 trace-seeded instructions
  - 6,148 statically expanded instructions
- **34,834 code bytes** (~3.32% of the full ROM; ~53% of the first 64 KiB window):
  - window 0: 6,503 instructions / 14,618 code bytes
  - window 1: 8,697 instructions / 20,216 code bytes
- **0 decode conflicts** (no instruction overlaps, no bank-window crossings, no failed decodes).
- **0 length-affecting flag conflicts:**
  - 42 instructions were executed with varying M/X flags; **none** are M/X-length-sensitive
    opcodes, so decoding/widths are unaffected.
  - 33 static paths reached already-decoded instructions with different M/X states; **none**
    at length-sensitive opcodes. These are the expected save/restore/shared-entry cases
    (`PHP`/`PLP` and `REP`/`SEP` helper prologues).
- Special labels are emitted for reset, native IRQ, and the vector block; the assembly has
  987 labels (targets, vector entries, block starts), and `asm/symbols.txt` lists all 15,200
  decoded instruction starts with origins/hit counts.

## 5. Round-trip verification

`tools/assemble65816.py` parses the generated assembly and reproduces the ROM:

```text
assembled 32 banks, 1048576 bytes, 987 labels
output sha256    e6bc0a595d5c7c4bc0bbb61ffe35a70288a77eb78544ed74682d489a9e6f07f4
reference sha256 e6bc0a595d5c7c4bc0bbb61ffe35a70288a77eb78544ed74682d489a9e6f07f4
ROUND-TRIP OK: assembled bytes are identical to reference ROM
```

The SHA-256 is exactly the Phase 0 ROM hash. This proves the emitted instructions encode to
the original bytes and no data byte was lost or reordered. The generated `.asm` tree is
self-contained: data is emitted as `.byte`, not referenced from the ROM.

## 6. Trace verification

`tools/verify_trace.py` re-checks the decode against raw instruction traces
(`SRTRACE1` records from the patched harness):

- 3 trace windows (boot, SPC-upload window, gameplay window), 407,539 records.
- 407,512 instruction executions checked for:
  - opcode byte identity,
  - exact instruction length / sequential fallthrough,
  - branch target membership (`taken` or `not taken`),
  - direct JSR/JSL/JMP/JML targets (bank-mirror-normalized),
  - M/X agreement for M/X-immediate opcodes.
- **0 problems.** 306 indirect call/jump targets and 27 interrupt dispatches were skipped by
  design (data-dependent targets / non-instruction dispatch points).

The earlier verifier caught one real syntax/control-flow subtlety (block-move `MVN/MVP`
re-executes at the same PC until the count expires), and the final verifier treats it
correctly.

## 7. Generated artifacts

| Artifact | Description |
| --- | --- |
| `asm/bank_00.asm` … `asm/bank_1F.asm` | 32 LoROM bank sources, 79,768 lines total (~6.9 MB), code decoded where known and `.byte` elsewhere. Each bank is labelled with canonical CPU range `$8N:8000–$8N:FFFF`. |
| `asm/symbols.txt` | 15,200 decoded instruction-start symbols plus vector notes. Canonical mirror addresses (`$80|window`) with file offsets, opcode, origin, hits and first frame. |
| `docs/PHASE1_report.json` | Machine-readable report (counts, per-bank stats, vector execution status, conflict lists). |
| `work/phase1/rebuild.sfc` | Assembled output (gitignored build artifact); SHA-256 matches the ROM. |
| `work/phase1_cov/*` | Coverage ext/WRAM/SPC binaries and per-frame hashes used as input. |

## 8. Limitations and Phase 2 inputs

1. **Un-decoded code remains.** 34.8 KB is decoded out of the ~64 KB engine window; the rest is
   emitted as `.byte`. Sources of remaining code include indirect call/jump handlers
   (data-driven tables), code paths not exercised by the current boot→New Game scenario, and
   data embedded alongside code. Phase 2 should:
   - record indirect-target pairs from traces and scan pointer tables around known
     `JMP (abs,x)`/`JSR (abs,x)` sites,
   - add more scripted scenarios (menus, dialogue, combat, map transitions) and widen
     trace coverage,
   - flag suspicious unclaimed binary blobs for separate data-format analysis.
2. **Custom assembler syntax.** `assemble65816.py` is intentionally small and only supports
   the emitted subset. If we later want standard-toolchain builds (ca65/asar), the syntax
   layer can be swapped without changing the decode logic.
3. **No SPC disassembly yet.** The audio driver image (ARAM `$0200–$0D47`, 2,888 bytes) and
   its 1,102 executed offsets are captured. Phase 2 can add an SPC700 disassembler and/or
   keep using the emulated SPC core for parity.
4. **Reference accuracy.** Still the LakeSnes-based harness; the planned second accurate
   core (bsnes/ares/Mesen2-class) remains required before pixel-exact claims.
5. **Data formats unknown.** Compression, graphics, text/script tables and map data have not
   been identified yet; `.byte` is the safe placeholder.

## 9. Reproduce

```sh
bash tools/phase1.sh
```

This rebuilds the harness if needed, regenerates coverage from the scripted scenario,
regenerates `asm/` and `docs/PHASE1_report.json`, assembles the ROM and asserts
byte-identical output, then regenerates trace windows and runs the verifier.

