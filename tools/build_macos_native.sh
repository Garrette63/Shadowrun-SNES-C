#!/usr/bin/env bash
# Cross-compile the macOS universal (x86_64 + arm64) release executable on
# Linux using Zig, a macOS 11.3 SDK, static SDL2, and Rust's ld64.lld
# (rust-lld -flavor darwin).  SDL2 is linked statically, so the package needs no
# bundled dylib.  SDL2 + snesrecomp build trees are cached under work/build/macos.
#
# Inputs:
#   VERSION        launcher version embedded in the binary (e.g. v1.0.31)
#   TOOLCHAIN_DIR  directory populated by tools/fetch_cross_toolchains.sh
#   ZIG            optional override for the Zig executable
#   MACOS_SDK_DIR  optional override for MacOSX11.3.sdk
#   SDL2_SRC_DIR   optional override for SDL2 source (2.32.10)
#   RUST_LLD       optional override for rust-lld
#   work/gen/      generated native sources from tools/phase9_native.sh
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
MACOS_SDK_DIR="${MACOS_SDK_DIR:-$TOOLCHAIN_DIR/MacOSX11.3.sdk}"
SDL2_SRC_DIR="${SDL2_SRC_DIR:-$TOOLCHAIN_DIR/SDL2-2.32.10}"
BUILD_DIR="${BUILD_DIR:-$ROOT/work/build/macos}"
OUT="${OUT:-$ROOT/build/macos/srrun_native}"

for f in work/gen/game_gen_native.c work/gen/vm_gen.c; do
    [ -f "$f" ] || { echo "missing $f; run tools/phase9_native.sh first" >&2; exit 1; }
done
[ -x "$ZIG" ] || { echo "missing Zig at $ZIG; run tools/fetch_cross_toolchains.sh" >&2; exit 1; }
[ -d "$MACOS_SDK_DIR/usr/include" ] || {
    echo "missing macOS SDK at $MACOS_SDK_DIR" >&2
    exit 1
}
[ -f "$SDL2_SRC_DIR/CMakeLists.txt" ] || {
    echo "missing SDL2 source at $SDL2_SRC_DIR" >&2
    exit 1
}

RUST_LLD="${RUST_LLD:-}"
if [ -z "$RUST_LLD" ] && command -v rustc >/dev/null 2>&1; then
    host="$(rustc -vV | awk '/^host:/{print $2}')"
    RUST_LLD="$(rustc --print sysroot)/lib/rustlib/$host/bin/rust-lld"
fi
if [ -z "$RUST_LLD" ] || [ ! -x "$RUST_LLD" ]; then
    RUST_LLD="$(find "${HOME}/.rustup/toolchains" -path '*/bin/rust-lld' \
                2>/dev/null | head -n 1 || true)"
fi
[ -n "$RUST_LLD" ] && [ -x "$RUST_LLD" ] || {
    echo "rust-lld not found; install Rust or set RUST_LLD=/path/to/rust-lld" >&2
    exit 1
}

mkdir -p "$BUILD_DIR/bin" "$(dirname "$OUT")"

make_wrappers() {
    local tag="$1" target="$2"
    cat > "$BUILD_DIR/bin/zig-$tag-cc" <<EOF
#!/usr/bin/env bash
args=(); while ((\$#)); do
    if [ "\$1" = "-arch" ]; then shift 2; else args+=("\$1"); shift; fi
done
exec "$ZIG" cc -target $target -isysroot "$MACOS_SDK_DIR" \\
    -F "$MACOS_SDK_DIR/System/Library/Frameworks" \\
    -I "$MACOS_SDK_DIR/usr/include" "\${args[@]}"
EOF
    cat > "$BUILD_DIR/bin/zig-$tag-cxx" <<EOF
#!/usr/bin/env bash
args=(); while ((\$#)); do
    if [ "\$1" = "-arch" ]; then shift 2; else args+=("\$1"); shift; fi
done
exec "$ZIG" c++ -target $target -isysroot "$MACOS_SDK_DIR" \\
    -F "$MACOS_SDK_DIR/System/Library/Frameworks" \\
    -I "$MACOS_SDK_DIR/usr/include" "\${args[@]}"
EOF
    chmod +x "$BUILD_DIR/bin/zig-$tag-cc" "$BUILD_DIR/bin/zig-$tag-cxx"
}

for arch in x86_64 arm64; do
    if [ "$arch" = "x86_64" ]; then
        target="x86_64-macos.11.0"
    else
        target="aarch64-macos.11.0"
    fi
    make_wrappers "$arch" "$target"

    sdl_build="$BUILD_DIR/sdl2-$arch-static"
    sdl_prefix="$BUILD_DIR/sdl2-$arch-prefix"
    sdl_archive="$BUILD_DIR/libSDL2-$arch-zig.a"
    if [ ! -f "$sdl_prefix/lib/libSDL2.a" ]; then
        echo "== macOS/$arch: building static SDL2 =="
        cmake -S "$SDL2_SRC_DIR" -B "$sdl_build" \
            -DCMAKE_SYSTEM_NAME=Darwin \
            -DCMAKE_OSX_SYSROOT="$MACOS_SDK_DIR" \
            -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
            -DCMAKE_OSX_ARCHITECTURES="$arch" \
            -DCMAKE_C_COMPILER="$BUILD_DIR/bin/zig-$arch-cc" \
            -DCMAKE_CXX_COMPILER="$BUILD_DIR/bin/zig-$arch-cxx" \
            -DCMAKE_INSTALL_NAME_TOOL=/bin/true \
            -DCMAKE_AR=/usr/bin/ar -DCMAKE_RANLIB=/usr/bin/ranlib \
            -DCMAKE_BUILD_TYPE=Release \
            -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DSDL_TESTS=OFF \
            >/dev/null
        cmake --build "$sdl_build" -j"$(nproc)" >/dev/null
        cmake --install "$sdl_build" --prefix "$sdl_prefix" >/dev/null
    fi
    if [ ! -f "$sdl_archive" ]; then
        echo "== macOS/$arch: archiving SDL2 for Zig lld =="
        mapfile -d '' sdl_objs < <(
            find "$sdl_build/CMakeFiles/SDL2-static.dir" -name '*.o' \
                -print0 | sort -z)
        "$ZIG" ar rcs "$sdl_archive" "${sdl_objs[@]}"
    fi

    echo "== macOS/$arch: building snesrecomp ($VERSION) =="
    sr_build="$BUILD_DIR/srlib-$arch"
    cmake -S third_party/snesrecomp -B "$sr_build" \
        -DCMAKE_SYSTEM_NAME=Darwin \
        -DCMAKE_OSX_SYSROOT="$MACOS_SDK_DIR" \
        -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0 \
        -DCMAKE_OSX_ARCHITECTURES="$arch" \
        -DCMAKE_C_COMPILER="$BUILD_DIR/bin/zig-$arch-cc" \
        -DCMAKE_CXX_COMPILER="$BUILD_DIR/bin/zig-$arch-cxx" \
        -DCMAKE_INSTALL_NAME_TOOL=/bin/true \
        -DCMAKE_AR=/usr/bin/ar -DCMAKE_RANLIB=/usr/bin/ranlib \
        -DCMAKE_BUILD_TYPE=Release \
        -DSNESRECOMP_MENU=OFF -DSNESRECOMP_BUILD_EXAMPLES=OFF \
        -DSHADOWRUN_VERSION="$VERSION" \
        -DSDL2_DIR="$sdl_prefix/lib/cmake/SDL2" >/dev/null
    cmake --build "$sr_build" -j"$(nproc)" >/dev/null
    sr_archive="$BUILD_DIR/libsnesrecomp-$arch-zig.a"
    rm -f "$sr_archive"
    mapfile -d '' sr_objs < <(
        find "$sr_build/CMakeFiles/snesrecomp.dir" -name '*.o' \
            -print0 | sort -z)
    "$ZIG" ar rcs "$sr_archive" "${sr_objs[@]}"

    echo "== macOS/$arch: compiling game objects =="
    obj_dir="$BUILD_DIR/obj-$arch"
    mkdir -p "$obj_dir"
    INC=(-I third_party/snesrecomp/include
         -I third_party/snesrecomp/src/native_hw
         -I "$sdl_prefix/include/SDL2"
         -I "$sdl_prefix/include")
    for src in tools/srrun.c tools/shadowrun_native.c tools/shadowrun_mouse.c \
               work/gen/game_gen_native.c work/gen/vm_gen.c; do
        obj="$obj_dir/$(basename "${src%.c}").o"
        "$BUILD_DIR/bin/zig-$arch-cc" -O2 -std=c17 -w "${INC[@]}" \
            -c "$src" -o "$obj"
    done

    crt="$(python3 tools/zig_compiler_rt.py "$ZIG" "$arch")"
    thin="$BUILD_DIR/srrun_native-$arch"
    echo "== macOS/$arch: linking $thin =="
    "$RUST_LLD" -flavor darwin -arch "$arch" \
        -platform_version macos 11.0 11.3 \
        -syslibroot "$MACOS_SDK_DIR" -adhoc_codesign \
        -o "$thin" "$obj_dir"/*.o "$sr_archive" "$sdl_archive" "$crt" \
        -lSystem -lm -lc++ \
        -framework CoreVideo -framework Cocoa -framework IOKit \
        -framework ForceFeedback -framework Carbon -framework CoreAudio \
        -framework AudioToolbox -framework AVFoundation -framework Foundation \
        -framework GameController -framework CoreHaptics -framework Metal \
        -framework QuartzCore
    file "$thin"
done

python3 tools/macho_universal.py "$OUT" \
    "$BUILD_DIR/srrun_native-x86_64" "$BUILD_DIR/srrun_native-arm64"
file "$OUT"
if ! grep -qx "$VERSION" <(strings "$OUT"); then
    echo "version $VERSION not found in $OUT" >&2
    exit 1
fi
echo "macOS universal executable ready: $OUT"

