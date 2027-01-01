#!/usr/bin/env bash
# Cross-compile the Windows x86_64 release executable on Linux using Zig + the
# official SDL2 MinGW development package.  The resulting executable links SDL2
# statically, so the release package needs no DLLs.
#
# Inputs:
#   VERSION          launcher version embedded in the binary (e.g. v1.0.31)
#   TOOLCHAIN_DIR    directory populated by tools/fetch_cross_toolchains.sh
#   ZIG              optional override for the Zig executable
#   SDL2_MINGW_DIR   optional override for SDL2-<ver>/x86_64-w64-mingw32
#   work/gen/        generated native sources from tools/phase9_native.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
VERSION="${VERSION:-${SHADOWRUN_VERSION:-}}"
if [ -z "$VERSION" ]; then
    echo "VERSION (or SHADOWRUN_VERSION) is required" >&2
    exit 1
fi

TOOLCHAIN_DIR="${TOOLCHAIN_DIR:-/tmp/tooling}"
ZIG="${ZIG:-$TOOLCHAIN_DIR/zig-x86_64-linux-0.14.1/zig}"
SDL2_MINGW_DIR="${SDL2_MINGW_DIR:-$TOOLCHAIN_DIR/sdl2-mingw/SDL2-2.32.10/x86_64-w64-mingw32}"
BUILD_DIR="${BUILD_DIR:-$ROOT/work/build/win}"
OUT="${OUT:-$ROOT/build/win/srrun_native.exe}"

for f in work/gen/game_gen_native.c work/gen/vm_gen.c; do
    [ -f "$f" ] || { echo "missing $f; run tools/phase9_native.sh first" >&2; exit 1; }
done
[ -x "$ZIG" ] || { echo "missing Zig at $ZIG; run tools/fetch_cross_toolchains.sh" >&2; exit 1; }
[ -f "$SDL2_MINGW_DIR/include/SDL2/SDL.h" ] || {
    echo "missing SDL2 MinGW headers under $SDL2_MINGW_DIR" >&2
    exit 1
}
[ -f "$SDL2_MINGW_DIR/lib/libSDL2.a" ] || {
    echo "missing SDL2 MinGW static library under $SDL2_MINGW_DIR/lib" >&2
    exit 1
}

mkdir -p "$BUILD_DIR/bin" "$BUILD_DIR/obj" "$(dirname "$OUT")"
cat > "$BUILD_DIR/bin/zig-win-cc" <<EOF
#!/usr/bin/env bash
exec "$ZIG" cc -target x86_64-windows-gnu "\$@"
EOF
cat > "$BUILD_DIR/bin/zig-win-cxx" <<EOF
#!/usr/bin/env bash
exec "$ZIG" c++ -target x86_64-windows-gnu "\$@"
EOF
chmod +x "$BUILD_DIR/bin/zig-win-cc" "$BUILD_DIR/bin/zig-win-cxx"

echo "== Windows: configuring snesrecomp ($VERSION) =="
cmake -S third_party/snesrecomp -B "$BUILD_DIR/srlib" \
    -DCMAKE_SYSTEM_NAME=Windows \
    -DCMAKE_C_COMPILER="$BUILD_DIR/bin/zig-win-cc" \
    -DCMAKE_CXX_COMPILER="$BUILD_DIR/bin/zig-win-cxx" \
    -DCMAKE_BUILD_TYPE=Release \
    -DSNESRECOMP_MENU=OFF \
    -DSNESRECOMP_BUILD_EXAMPLES=OFF \
    -DSHADOWRUN_VERSION="$VERSION" \
    -DSDL2_DIR="$SDL2_MINGW_DIR/lib/cmake/SDL2" >/dev/null
cmake --build "$BUILD_DIR/srlib" -j"$(nproc)" >/dev/null

echo "== Windows: compiling game objects =="
INC=(-I third_party/snesrecomp/include
     -I third_party/snesrecomp/src/native_hw
     -I "$SDL2_MINGW_DIR/include/SDL2")
for src in tools/srrun.c tools/shadowrun_native.c tools/shadowrun_mouse.c \
           work/gen/game_gen_native.c work/gen/vm_gen.c; do
    obj="$BUILD_DIR/obj/$(basename "${src%.c}").o"
    "$BUILD_DIR/bin/zig-win-cc" -O2 -std=c17 -w "${INC[@]}" -c "$src" -o "$obj"
done

echo "== Windows: linking $OUT =="
"$BUILD_DIR/bin/zig-win-cxx" -o "$OUT" "$BUILD_DIR"/obj/*.o \
    "$BUILD_DIR/srlib/libsnesrecomp.a" "$SDL2_MINGW_DIR/lib/libSDL2.a" \
    -lwinmm -lcfgmgr32 -lole32 -loleaut32 -luuid -lsetupapi -lversion \
    -limm32 -ladvapi32 -luser32 -lgdi32 -lshell32 -lcomdlg32 -lws2_32 \
    -lm -static-libgcc -static-libstdc++

file "$OUT"
if ! grep -qx "$VERSION" <(strings "$OUT"); then
    echo "version $VERSION not found in $OUT" >&2
    exit 1
fi
echo "Windows executable ready: $OUT"
