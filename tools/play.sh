#!/usr/bin/env bash
# DEPRECATED: legacy hybrid Shadowrun build (translated C + genuine 65816 CPU).
# The hybrid path is deprecated; do not add features or fixes here.
# Use tools/play_native.sh or the Desktop "Shadowrun (Native)" shortcut for the
# only supported target: the strict native build.
# Keys (snes9x-style): Z=B  X=Y  A=A  S=X  Q=L  W=R  Enter=Start  RShift=Select  Arrows=D-pad
# Close the window or press Escape to quit.
set -euo pipefail
echo "DEPRECATED: tools/play.sh launches the hybrid build; use tools/play_native.sh (strict native) instead." >&2
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
if [ ! -x build/srhybrid ]; then
  echo "build/srhybrid not found. Run: bash tools/phase3.sh" >&2
  exit 1
fi
exec ./build/srhybrid --rom "$ROOT/Shadowrun (USA).sfc" --frames 0 --intercept "$@"
