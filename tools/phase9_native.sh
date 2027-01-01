#!/usr/bin/env bash
# Native frame-driver pipeline: build the CPU-free native frame driver, lift the
# selected routines + flat script VM, and verify strict native parity across all
# supported scripted scenarios (no interpreter fallback allowed).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
ROM="${ROM:-$ROOT/Shadowrun (USA).sfc}"
SR="$ROOT/third_party/snesrecomp"
BASELINES="$ROOT/tests/baselines"

if [ ! -f "$ROM" ]; then echo "ROM not found: $ROM" >&2; exit 1; fi
mkdir -p build work/gen

# Configure every build so the launcher's build version follows the current
# GitHub release tag (SHADOWRUN_VERSION=vX.Y.Z overrides it for release builds
# made before the tag exists).
cmake -S "$SR" -B "$SR/build" -DSNESRECOMP_MENU=OFF -DCMAKE_BUILD_TYPE=Release \
  -DSHADOWRUN_VERSION="${SHADOWRUN_VERSION:-}" \
  -DCMAKE_EXE_LINKER_FLAGS=-lm >/dev/null
cmake --build "$SR/build" -j"$(nproc)" >/dev/null

# Portable save contexts do not depend on host stack/code addresses; the
# non-PIE flags are retained for the native runtime's fixed-layout helpers.
CFLAGS_SR=(-O2 -std=c17 -w -fno-pie -I "$SR/include" -I "$SR/src/native_hw")
SDL_FLAGS=$(sdl2-config --cflags --libs)

SCENARIOS=(
  "boot_to_gameplay 5800"
  "boot_to_newgame 3000"
  "title_cursor_down 2400"
  "gameplay_extended 10000"
  "gameplay_fuzz2 14000"
)

: > work/gen/routines_ind.raw

for entry in "${SCENARIOS[@]}"; do
  name="${entry%% *}"
  frames="${entry##* }"
  basecsv="work/gen/base_${name}.csv"
  prof="work/gen/profile_${name}.log"
  # Recorded golden baseline/profile data lives in tests/baselines so a clean
  # checkout verifies with native-only tooling (no emulator regeneration).
  [ -f "$basecsv" ] || cp "$BASELINES/base_${name}.csv" "$basecsv"
  [ -f "$prof" ]    || cp "$BASELINES/profile_${name}.log" "$prof"
  if [ ! -f "$basecsv" ] || [ ! -f "$prof" ]; then
    echo "missing golden baseline for $name in $BASELINES" >&2
    exit 1
  fi
  grep '^PROF ' "$prof" | awk '{print $2, $4, $5}' >> work/gen/routines_ind.raw || true
done
awk '!seen[$1]++' work/gen/routines_ind.raw > work/gen/routines_ind.txt
rm -f work/gen/routines_ind.raw

# Add reset/NMI vectors from bank $00 (slow ROM timing), the bank-$80
# soft-reset target, the lifted main-thread spine, and every script-command
# table entry from the VM dispatcher.
cp work/gen/routines_ind.txt work/gen/routines_native.txt
printf '00E34C 30 JSR\n00C0E2 30 JSR\n80A0B6 00 JSL\n80A0EB 00 JSR\n80E34C 30 JSR\n' \
  >> work/gen/routines_native.txt
# Closure tools add unprofiled targets with P=00. Apply known entry states for
# width-sensitive routines (e.g. $80908C is entered with an 8-bit accumulator).
python3 tools/apply_routine_overrides.py work/gen/routines_native.txt \
  tools/routine_overrides.txt | tee work/gen/routine_overrides.log
# Streamed NMI handlers ($81EBD7 command 2) are not reachable by static call
# closure; seed them from the ROM so unprofiled modes (intro movie, etc.) don't
# abort on a missing native routine.
python3 tools/close_nmi_targets.py "$ROM" work/gen/routines_native.txt \
  | tee work/gen/nmi_targets.log
python3 tools/add_script_commands.py "$ROM" work/gen/routines_native.txt \
  | tee work/gen/script_commands.log

# Lift the whole script VM + B8AF/C43E/D156/808691 as one flat native state
# machine, then iterate the direct call graph to a fixed point.
python3 tools/autogen_vm.py "$ROM" work/gen/vm_gen.c \
  | tee work/gen/autogen_vm.log

for round in 1 2 3 4 5 6; do
  python3 tools/autogen_exact.py "$ROM" work/gen/routines_native.txt work/gen/game_gen_native.c \
    | tee work/gen/autogen_native.log
  cp work/gen/routines_native.txt work/gen/routines_native.before
  python3 tools/close_native_targets.py work/gen/routines_native.txt \
    work/gen/game_gen_native.c work/gen/vm_gen.c \
    | tee -a work/gen/autogen_native.log
  python3 tools/close_indirect_targets.py "$ROM" work/gen/routines_native.txt \
    work/gen/game_gen_native.c work/gen/vm_gen.c \
    | tee -a work/gen/autogen_native.log
  if cmp -s work/gen/routines_native.txt work/gen/routines_native.before; then
    rm -f work/gen/routines_native.before
    break
  fi
done
rm -f work/gen/routines_native.before

# Make actor sprite OAM emitters wide-view aware (runtime gated; native output
# stays byte-identical).
python3 tools/patch_wide_emitters.py work/gen/game_gen_native.c
# Give action-menu Talk/Give/Use the R-button hotkey/prompt (live only).
python3 tools/patch_action_hotkeys.py work/gen/game_gen_native.c

gcc "${CFLAGS_SR[@]}" -no-pie -o build/srrun_native tools/srrun.c \
  work/gen/game_gen_native.c work/gen/vm_gen.c tools/shadowrun_native.c \
  tools/shadowrun_mouse.c \
  "$SR/build/libsnesrecomp.a" $SDL_FLAGS -lm -lpthread

for entry in "${SCENARIOS[@]}"; do
  name="${entry%% *}"
  frames="${entry##* }"
  script="tests/scripts/${name}.txt"
  pad=$(python3 tools/refscript_to_padenv.py "$script")
  echo "== strict native run: $name ($frames frames) =="
  if ! SMK_INTERP_ADDRDBG=1 SNESRECOMP_PAD_SCRIPT="$pad" ./build/srrun_native \
      --headless --rom "$ROM" --frames "$frames" --native \
      --csv "work/gen/native_${name}.csv" \
      > "work/gen/native_${name}.out" 2>&1; then
    echo "strict native run failed: $name"
    tail -30 "work/gen/native_${name}.out"
    exit 1
  fi
done

python3 - <<'PY'
import sys

SCENARIOS = [
    ("boot_to_gameplay", 5800),
    ("boot_to_newgame", 3000),
    ("title_cursor_down", 2400),
    ("gameplay_extended", 10000),
    ("gameplay_fuzz2", 14000),
]

def load(path):
    rows = {}
    for i, line in enumerate(open(path)):
        if i == 0:
            continue
        a = line.strip().split(",")
        rows[int(a[0])] = a
    return rows

bad = 0
for name, nframes in SCENARIOS:
    base = load(f"work/gen/base_{name}.csv")
    nat = load(f"work/gen/native_{name}.csv")
    out = open(f"work/gen/native_{name}.out").read()
    mism = [f for f in range(nframes)
            if f not in base or f not in nat or base[f][2] != nat[f][2]]
    interp = out.count("[INTERP]")
    print(f"{name}: {nframes - len(mism)}/{nframes} matches, fallback={interp}")
    if mism:
        print("  first mismatches:", mism[:10])
        bad = 1
    if interp:
        bad = 1
if bad:
    sys.exit(1)
print("Strict native multi-scenario parity passed.")
PY



