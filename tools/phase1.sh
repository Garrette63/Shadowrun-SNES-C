#!/usr/bin/env bash
# DEPRECATED (emulated reference harness): Phase 1 pipeline
# scenario run -> coverage -> disassembly -> round-trip rebuild -> trace verification.
# Historical only; the supported target is the strict native build (tools/phase9_native.sh).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ROM="${ROM:-$ROOT/Shadowrun (USA).sfc}"
# Historical baseline: Phase 2 now owns the top-level asm/ tree (deeper scenario).
ASM="$ROOT/work/phase1/asm"

if [ ! -f "$ROM" ]; then
  echo "ROM not found: $ROM" >&2
  exit 1
fi
mkdir -p build work/phase1_cov work/phase1_trace work/phase1/asm "$ASM" docs
if [ ! -x build/refrun ]; then
  make -C tools
fi

echo "== 1/4 coverage run (boot -> new game, 3000 frames) =="
./build/refrun --rom "$ROM" --frames 3000 --script tests/scripts/boot_to_newgame.txt --out work/phase1_cov

echo "== 2/4 disassembly + static expansion =="
python3 tools/disasm65816.py \
  --rom "$ROM" \
  --cov-ext work/phase1_cov/coverage_ext.bin \
  --out-asm "$ASM" \
  --out-report docs/PHASE1_report.json \
  --symbols "$ASM/symbols.txt"

echo "== 3/4 round-trip assemble + byte-identical check =="
python3 tools/assemble65816.py --asm-dir "$ASM" --out work/phase1/rebuild.sfc --rom "$ROM"

echo "== 4/4 trace verification windows =="
./build/refrun --rom "$ROM" --frames 4 --out work/phase1_trace/boot \
  --trace work/phase1_trace/boot_trace.bin --trace-frames 4 >/dev/null
./build/refrun --rom "$ROM" --frames 2960 --script tests/scripts/boot_to_newgame.txt \
  --out work/phase1_trace/game --trace work/phase1_trace/game_trace.bin \
  --trace-start 2950 --trace-frames 2 >/dev/null
python3 tools/verify_trace.py --rom "$ROM" \
  --cov-ext work/phase1_cov/coverage_ext.bin \
  --trace work/phase1_trace/boot_trace.bin \
  --trace work/phase1_trace/game_trace.bin \
  --max-report 5

echo "Phase 1 pipeline complete."
