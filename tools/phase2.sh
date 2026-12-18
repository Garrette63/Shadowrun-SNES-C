#!/usr/bin/env bash
# DEPRECATED (emulated reference harness): Phase 2 pipeline
# deeper scenario, coverage, bsnes cross-check, disassembly/rebuild/verify.
# Historical only; the supported target is the strict native build (tools/phase9_native.sh).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ROM="${ROM:-$ROOT/Shadowrun (USA).sfc}"
CORE="$ROOT/third_party/bsnes-libretro/bsnes_libretro.so"
PATCH="$ROOT/tools/patches/bsnes-memory-exports.patch"

if [ ! -f "$ROM" ]; then
  echo "ROM not found: $ROM" >&2
  exit 1
fi
mkdir -p build work/phase2 work/phase2_cov work/lr_deep asm docs

if [ ! -x build/refrun ] || [ ! -x build/lrrun ]; then
  make -C tools
fi

if [ ! -f "$CORE" ]; then
  echo "== building libretro bsnes core (one-time) =="
  if [ ! -d "$ROOT/third_party/bsnes-libretro" ]; then
    git clone --depth 1 https://github.com/libretro/bsnes.git "$ROOT/third_party/bsnes-libretro"
  fi
  cd "$ROOT/third_party/bsnes-libretro"
  if git apply --check "$PATCH" >/dev/null 2>&1; then
    git apply "$PATCH"
  fi
  make -j"$(nproc)"
  cd "$ROOT"
fi

echo "== 1/5 LakeSnes deeper scenario + coverage + trace window =="
./build/refrun --rom "$ROM" --frames 5800 --script tests/scripts/boot_to_gameplay.txt --out work/phase2_cov \
  --dump-frames 4400,5000,5600,5799 \
  --trace work/phase2/trace_5000.bin --trace-start 5000 --trace-frames 2

echo "== 2/5 bsnes deeper scenario =="
./build/lrrun --rom "$ROM" --frames 5800 --script tests/scripts/boot_to_gameplay.txt --out work/lr_deep \
  --dump-frames 4400,5000,5600,5799

echo "== 3/5 cross-core comparison =="
python3 tools/compare_cores.py --ref-csv work/phase2_cov/frames.csv --lr-csv work/lr_deep/frames.csv \
  --ref-dumps work/phase2_cov --lr-dumps work/lr_deep | tee work/phase2/compare_cores.txt
for f in 4400 5000 5600 5799; do
  printf 'frame %s pixel comparison: ' "$f"
  python3 tools/compare_frames.py \
    --ref "work/phase2_cov/frame_$(printf %05d "$f")/fb.bin" \
    --lr "work/lr_deep/frame_$(printf %05d "$f")/fb.rgba" \
    --lr-meta "work/lr_deep/frame_$(printf %05d "$f")/fb.txt"
done | tee -a work/phase2/compare_cores.txt

echo "== 4/5 disassembly + byte-identical rebuild =="
python3 tools/disasm65816.py --rom "$ROM" --cov-ext work/phase2_cov/coverage_ext.bin \
  --out-asm asm --out-report docs/PHASE2_report.json --symbols asm/symbols.txt
python3 tools/assemble65816.py --asm-dir asm --out work/phase2/rebuild.sfc --rom "$ROM"

echo "== 5/5 trace verification =="
./build/refrun --rom "$ROM" --frames 4 --out work/phase2/boot \
  --trace work/phase2/boot_trace.bin --trace-frames 4 >/dev/null
python3 tools/verify_trace.py --rom "$ROM" --cov-ext work/phase2_cov/coverage_ext.bin \
  --trace work/phase2/boot_trace.bin --trace work/phase2/trace_5000.bin --max-report 5

echo "Phase 2 pipeline complete."
