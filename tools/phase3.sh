#!/usr/bin/env bash
# DEPRECATED: Phase 3 hybrid pipeline (translated C + genuine 65816 CPU).
# The hybrid path is deprecated; do not add features or fixes here.
# The supported target is the strict native build: bash tools/phase9_native.sh
set -euo pipefail
echo "DEPRECATED: tools/phase3.sh builds the hybrid path; use tools/phase9_native.sh (strict native) instead." >&2
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ROM="${ROM:-$ROOT/Shadowrun (USA).sfc}"
SR="$ROOT/third_party/snesrecomp"
PATCH="$ROOT/tools/patches/snesrecomp-intercepts.patch"

if [ ! -f "$ROM" ]; then echo "ROM not found: $ROM" >&2; exit 1; fi
mkdir -p build work/gen docs

if [ ! -d "$SR" ]; then
  git clone --depth 1 https://github.com/sp00nznet/snesrecomp.git "$SR"
  git -C "$SR" submodule update --init --recursive
fi
if ! grep -q 's_intercepts\[1024\]' "$SR/src/recomp_interp.c"; then
  git -C "$SR" apply --check "$PATCH" 2>/dev/null && git -C "$SR" apply "$PATCH"
fi
if [ ! -f "$SR/build/libsnesrecomp.a" ] || [ ! -f "$SR/build/liblakesnes_hw.a" ]; then
  cmake -S "$SR" -B "$SR/build" -DSNESRECOMP_MENU=OFF -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_EXE_LINKER_FLAGS=-lm >/dev/null
fi
cmake --build "$SR/build" -j"$(nproc)" >/dev/null

CFLAGS_SR=(-O2 -std=c17 -w -I "$SR/include" -I "$SR/ext/LakeSnes/snes")
SDL_FLAGS=$(sdl2-config --cflags --libs)
gcc "${CFLAGS_SR[@]}" -o build/srrun tools/srrun.c \
  "$SR/build/libsnesrecomp.a" "$SR/build/liblakesnes_hw.a" $SDL_FLAGS -lm -lpthread

PAD=$(python3 tools/refscript_to_padenv.py tests/scripts/boot_to_gameplay.txt)
echo "== profiling (5800 frames) =="
SNESRECOMP_PAD_SCRIPT="$PAD" ./build/srrun --headless --rom "$ROM" \
  --frames 5800 --profile 400 > work/gen/profile.out 2> work/gen/profile.log
grep '^PROF ' work/gen/profile.log | awk '{print $2, $4, $5}' > work/gen/routines.txt
wc -l work/gen/routines.txt

echo "== autogen 65816 -> C (exact cycle totals) =="
python3 tools/autogen_exact.py "$ROM" work/gen/routines.txt work/gen/game_gen.c \
  | tee work/gen/autogen.log

echo "== spin-wait yield injection (optional experimental) =="
if [ "${EXPERIMENTAL_YIELD:-0}" = "1" ]; then
  python3 tools/patch_spin_loops.py --in work/gen/game_gen.c --out work/gen/game_gen_yield.c
  GEN_C=work/gen/game_gen_yield.c
  REG_FLAGS=(--spin-yielded)
  echo "experimental yield build enabled (may break outer-frame parity)"
else
  GEN_C=work/gen/game_gen.c
  REG_FLAGS=()
fi

echo "== registration + dependency pruning =="
python3 tools/gen_snesrecomp_regs.py --list work/gen/routines.txt \
  --gen-c "$GEN_C" --out work/gen/gen_regs.c \
  --max-intercept 512 --max-validate 64 --allow-spin --allow-block-move \
  --force-prune 81E77D "${REG_FLAGS[@]}"

gcc "${CFLAGS_SR[@]}" -o build/srhybrid tools/srrun.c "$GEN_C" work/gen/gen_regs.c \
  "$SR/build/libsnesrecomp.a" "$SR/build/liblakesnes_hw.a" $SDL_FLAGS -lm -lpthread

echo "== lockstep validation (first 600 frames, max 20 calls/routine) =="
SNESRECOMP_VALIDATE_MAX=20 ./build/srhybrid --headless --rom "$ROM" \
  --frames 600 --validate > work/gen/validate.out 2>&1 || true
grep -E 'VALIDATE|fail' work/gen/validate.out | head -20 || true

echo "== hybrid playable run (3000 frames with input script) =="
SNESRECOMP_PAD_SCRIPT="$PAD" ./build/srhybrid --headless --rom "$ROM" \
  --frames 3000 --intercept --csv work/gen/hybrid.csv

echo "Phase 3 pipeline complete."
