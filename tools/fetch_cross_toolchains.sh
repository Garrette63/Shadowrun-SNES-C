#!/usr/bin/env bash
# Download and cache the cross-toolchain inputs used by the release pipeline:
#   - Zig 0.14.1 (Linux x86_64 host, Windows x86_64 + macOS x86_64/arm64 targets)
#   - macOS 11.3 SDK (headers/libraries for Zig's macOS target)
#   - SDL2 2.32.10 source (static macOS builds) and MinGW devel package
# Everything is cached under TOOLCHAIN_DIR (default: /tmp/tooling).
set -euo pipefail

TOOLCHAIN_DIR="${TOOLCHAIN_DIR:-/tmp/tooling}"
ZIG_VER="0.14.1"
ZIG_DIR="zig-x86_64-linux-${ZIG_VER}"
ZIG_TAR="${ZIG_DIR}.tar.xz"
ZIG_URL="https://ziglang.org/download/${ZIG_VER}/${ZIG_TAR}"
ZIG_SHA="24aeeec8af16c381934a6cd7d95c807a8cb2cf7df9fa40d359aa884195c4716c"

SDK_NAME="MacOSX11.3.sdk"
SDK_TAR="${SDK_NAME}.tar.xz"
SDK_URL="https://github.com/phracker/MacOSX-SDKs/releases/download/11.3/${SDK_TAR}"
SDK_SHA="cd4f08a75577145b8f05245a2975f7c81401d75e9535dcffbb879ee1deefcbf4"

SDL2_VER="2.32.10"
SDL2_DIR="SDL2-${SDL2_VER}"
SDL2_TAR="${SDL2_DIR}.tar.gz"
SDL2_URL="https://github.com/libsdl-org/SDL/releases/download/release-${SDL2_VER}/${SDL2_TAR}"
SDL2_SHA="5f5993c530f084535c65a6879e9b26ad441169b3e25d789d83287040a9ca5165"

SDL2_MINGW_ZIP="SDL2-devel-${SDL2_VER}-mingw.zip"
SDL2_MINGW_URL="https://github.com/libsdl-org/SDL/releases/download/release-${SDL2_VER}/${SDL2_MINGW_ZIP}"
SDL2_MINGW_SHA="f15cff5fca62ec9381a016ef1d42a95c638cd72d2f226ba5781c76fe43dbd1ac"

for tool in curl tar unzip python3; do
    command -v "$tool" >/dev/null 2>&1 || {
        echo "missing required tool: $tool" >&2
        exit 1
    }
done

mkdir -p "$TOOLCHAIN_DIR"
cd "$TOOLCHAIN_DIR"

fetch() {
    local url="$1" out="$2" sha="$3"
    if [ ! -f "$out" ]; then
        echo "downloading $out"
        curl -fSL --retry 3 --output "${out}.part" "$url"
        mv "${out}.part" "$out"
    fi
    echo "${sha}  ${out}" | sha256sum -c -
}

fetch "$ZIG_URL" "$ZIG_TAR" "$ZIG_SHA"
if [ ! -x "$ZIG_DIR/zig" ]; then
    echo "extracting $ZIG_TAR"
    tar -xf "$ZIG_TAR"
fi

fetch "$SDK_URL" "$SDK_TAR" "$SDK_SHA"
if [ ! -d "$SDK_NAME" ]; then
    echo "extracting $SDK_TAR"
    tar -xf "$SDK_TAR"
fi

fetch "$SDL2_URL" "$SDL2_TAR" "$SDL2_SHA"
if [ ! -d "$SDL2_DIR" ]; then
    echo "extracting $SDL2_TAR"
    tar -xf "$SDL2_TAR"
fi

fetch "$SDL2_MINGW_URL" "$SDL2_MINGW_ZIP" "$SDL2_MINGW_SHA"
if [ ! -d "sdl2-mingw/$SDL2_DIR/x86_64-w64-mingw32" ]; then
    echo "extracting $SDL2_MINGW_ZIP"
    rm -rf sdl2-mingw
    mkdir -p sdl2-mingw
    unzip -q "$SDL2_MINGW_ZIP" -d sdl2-mingw
fi

cat <<EOF
Cross toolchains ready under: $TOOLCHAIN_DIR
  Zig:        $TOOLCHAIN_DIR/$ZIG_DIR/zig
  macOS SDK:  $TOOLCHAIN_DIR/$SDK_NAME
  SDL2 src:   $TOOLCHAIN_DIR/$SDL2_DIR
  SDL2 MinGW: $TOOLCHAIN_DIR/sdl2-mingw/$SDL2_DIR/x86_64-w64-mingw32
EOF
