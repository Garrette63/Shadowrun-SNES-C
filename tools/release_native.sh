#!/usr/bin/env bash
# Build, verify, and package a Shadowrun native release.
#
#   bash tools/release_native.sh [VERSION] [options]
#
# VERSION defaults to the next patch after the latest git tag (v1.0.30 ->
# v1.0.31).  Options:
#   --skip-verify       reuse an existing build/srrun_native (not recommended)
#   --skip-windows      skip the Windows package
#   --skip-macos        skip the macOS universal package
#   --skip-deltas       do not build previous-tag delta update packages
#   --skip-package-check do not run the packaged Linux headless smoke test
#
# Outputs into release-assets/ (override with RELEASE_ASSETS_DIR):
#   shadowrun-native-linux-x86_64.tar.gz
#   shadowrun-native-windows-x86_64.zip
#   shadowrun-native-macos-universal.zip
#   shadowrun-native-<platform>-delta-<prev>-to-<version>.<ext>
#   SHA256SUMS.txt
#
# Prerequisites are documented in docs/RELEASING.md.  Cross toolchains are
# fetched once with: bash tools/fetch_cross_toolchains.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

VERSION=""
SKIP_VERIFY=0
SKIP_WINDOWS=0
SKIP_MACOS=0
SKIP_DELTAS=0
SKIP_PACKAGE_CHECK=0
ASSETS_DIR="${RELEASE_ASSETS_DIR:-$ROOT/release-assets}"
for arg in "$@"; do
    case "$arg" in
        --skip-verify) SKIP_VERIFY=1 ;;
        --skip-windows) SKIP_WINDOWS=1 ;;
        --skip-macos) SKIP_MACOS=1 ;;
        --skip-deltas) SKIP_DELTAS=1 ;;
        --skip-package-check) SKIP_PACKAGE_CHECK=1 ;;
        -h|--help)
            sed -n '2,22p' "$0"
            exit 0
            ;;
        v[0-9]*.[0-9]*.[0-9]*) VERSION="$arg" ;;
        *)
            echo "unknown argument: $arg" >&2
            exit 2
            ;;
    esac
done

if [ -z "$VERSION" ]; then
    if [ -n "${VERSION_OVERRIDE:-}" ]; then
        VERSION="$VERSION_OVERRIDE"
    else
        latest="$(git describe --tags --abbrev=0 2>/dev/null || echo v1.0.0)"
        base="${latest#v}"
        major="${base%%.*}"
        rest="${base#*.}"
        minor="${rest%%.*}"
        patch="${rest#*.}"
        patch="${patch%%[^0-9]*}"
        if ! [[ "$major$minor$patch" =~ ^[0-9]+$ ]]; then
            echo "could not derive next version from tag '$latest'; pass VERSION" >&2
            exit 1
        fi
        VERSION="v${major}.${minor}.$((patch + 1))"
    fi
fi
if ! [[ "$VERSION" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "invalid version '$VERSION' (expected vX.Y.Z)" >&2
    exit 1
fi

echo "== Release version: $VERSION =="
if [ -n "$(git status --porcelain --untracked-files=no)" ]; then
    echo "WARNING: tracked source changes are uncommitted; commit them before tagging." >&2
fi

if [ "$SKIP_VERIFY" -eq 0 ]; then
    echo "== Running strict native verification/build (tools/phase9_native.sh) =="
    SHADOWRUN_VERSION="$VERSION" bash tools/phase9_native.sh
else
    echo "== Skipping verification (--skip-verify) =="
    [ -x build/srrun_native ] || {
        echo "build/srrun_native missing; run without --skip-verify first" >&2
        exit 1
    }
fi
if ! grep -qx "$VERSION" <(strings build/srrun_native); then
    echo "build/srrun_native does not contain version $VERSION" >&2
    exit 1
fi

STAGE="$ROOT/work/release-stage"
rm -rf "$STAGE"
mkdir -p "$STAGE" "$ASSETS_DIR"

stage_common() {
    local dest="$1"
    mkdir -p "$dest/licenses"
    cp "$ROOT/README.md" "$dest/README.md"
    python3 "$ROOT/tools/readme_to_txt.py" "$VERSION" \
        "$ROOT/README.md" "$dest/README.txt"
    cp "$ROOT/third_party/snesrecomp/LICENSES/imgui-MIT.txt" "$dest/licenses/"
    cp "$ROOT/third_party/snesrecomp/LICENSES/LakeSnes-MIT.txt" "$dest/licenses/"
    cp "$ROOT/third_party/snesrecomp/LICENSES/stb-MIT-or-Unlicense.txt" "$dest/licenses/"
    cp "$ROOT/third_party/snesrecomp/ext/LakeSnes/LICENSE.txt" \
        "$dest/licenses/LakeSnes-LICENSE.txt"
    cp "$ROOT/third_party/snesrecomp/LICENSE" "$dest/licenses/snesrecomp-MIT.txt"
    cp "$ROOT/third_party/snesrecomp/NOTICE" "$dest/licenses/snesrecomp-NOTICE.txt"
    cp "$ROOT/packaging/licenses/SDL2-zlib.txt" "$dest/licenses/SDL2-zlib.txt"
    cp -a "$ROOT/shaders" "$dest/shaders"
    cp -a "$ROOT/enhanced" "$dest/enhanced"
}

# --- Linux package ---------------------------------------------------------
LINUX_DIR="$STAGE/shadowrun-native-linux-x86_64"
echo "== Staging Linux package =="
stage_common "$LINUX_DIR"
install -m 0755 "$ROOT/build/srrun_native" "$LINUX_DIR/srrun_native"
install -m 0755 "$ROOT/packaging/linux/play_native.sh" "$LINUX_DIR/play_native.sh"
install -m 0755 "$ROOT/packaging/linux/install-desktop-shortcut.sh" \
    "$LINUX_DIR/install-desktop-shortcut.sh"
mkdir -p "$LINUX_DIR/lib"
cp "$ROOT/packaging/linux/runtime/libSDL2-2.0.so.0" "$LINUX_DIR/lib/"

# --- Windows package -------------------------------------------------------
WIN_DIR="$STAGE/shadowrun-native-windows-x86_64"
if [ "$SKIP_WINDOWS" -eq 0 ]; then
    echo "== Building Windows package =="
    VERSION="$VERSION" bash "$ROOT/tools/build_windows_native.sh"
else
    echo "== Skipping Windows build (--skip-windows) =="
    [ -f "$ROOT/build/win/srrun_native.exe" ] || {
        echo "build/win/srrun_native.exe missing" >&2; exit 1; }
fi
stage_common "$WIN_DIR"
cp "$ROOT/build/win/srrun_native.exe" "$WIN_DIR/srrun_native.exe"
cp "$ROOT/packaging/windows/play_native.bat" "$WIN_DIR/play_native.bat"
cp "$ROOT/packaging/windows/launch-hidden.vbs" "$WIN_DIR/launch-hidden.vbs"
cp "$ROOT/packaging/windows/create-shortcut.cmd" "$WIN_DIR/create-shortcut.cmd"
cp "$ROOT/packaging/windows/create-shortcut.ps1" "$WIN_DIR/create-shortcut.ps1"

# --- macOS package ---------------------------------------------------------
MAC_DIR="$STAGE/shadowrun-native-macos-universal"
if [ "$SKIP_MACOS" -eq 0 ]; then
    echo "== Building macOS universal package =="
    VERSION="$VERSION" bash "$ROOT/tools/build_macos_native.sh"
else
    echo "== Skipping macOS build (--skip-macos) =="
    [ -f "$ROOT/build/macos/srrun_native" ] || {
        echo "build/macos/srrun_native missing" >&2; exit 1; }
fi
stage_common "$MAC_DIR"
install -m 0755 "$ROOT/build/macos/srrun_native" "$MAC_DIR/srrun_native"
install -m 0755 "$ROOT/packaging/macos/play_native.command" \
    "$MAC_DIR/play_native.command"
cp "$ROOT/packaging/macos/README-macOS.txt" "$MAC_DIR/README-macOS.txt"

# --- Update manifests ------------------------------------------------------
echo "== Writing update manifests =="
python3 "$ROOT/tools/make_update_manifest.py" "$LINUX_DIR"
python3 "$ROOT/tools/make_update_manifest.py" "$WIN_DIR"
python3 "$ROOT/tools/make_update_manifest.py" "$MAC_DIR"

# --- Archives --------------------------------------------------------------
echo "== Creating release archives =="
rm -f "$ASSETS_DIR"/*.tar.gz "$ASSETS_DIR"/*.zip \
      "$ASSETS_DIR/SHA256SUMS.txt"
tar -czf "$ASSETS_DIR/shadowrun-native-linux-x86_64.tar.gz" \
    -C "$STAGE" shadowrun-native-linux-x86_64
(cd "$STAGE" && zip -qr -X \
    "$ASSETS_DIR/shadowrun-native-windows-x86_64.zip" \
    shadowrun-native-windows-x86_64)
(cd "$STAGE" && zip -qr -X \
    "$ASSETS_DIR/shadowrun-native-macos-universal.zip" \
    shadowrun-native-macos-universal)

# --- Incremental update packages ------------------------------------------
if [ "$SKIP_DELTAS" -eq 0 ]; then
    PREV_TAG="${PREV_TAG:-}"
    if [ -z "$PREV_TAG" ]; then
        PREV_TAG="$(git describe --tags --abbrev=0 --exclude="$VERSION" \
                    2>/dev/null || true)"
    fi
    if [ -n "$PREV_TAG" ] && [ "$PREV_TAG" != "$VERSION" ]; then
        echo "== Building delta update packages ($PREV_TAG -> $VERSION) =="
        DELTA_ROOT="$STAGE/delta"
        rm -rf "$DELTA_ROOT"
        mkdir -p "$DELTA_ROOT"
        make_delta() {
            local platform="$1" archive="$2" ext="$3"
            local stage_dir="$4" force_exe="$5"
            local base; base="$(basename "$stage_dir")"
            local prev_file="$DELTA_ROOT/prev-$platform.$ext"
            local prev_extract="$DELTA_ROOT/prev-$platform"
            local delta_parent="$DELTA_ROOT/new-$platform"
            local delta_stage="$delta_parent/$base"
            rm -rf "$prev_extract" "$delta_parent"
            mkdir -p "$prev_extract" "$delta_stage"
            if ! git show "$PREV_TAG:release-assets/$archive" \
                    > "$prev_file" 2>/dev/null || [ ! -s "$prev_file" ]; then
                echo "  $platform: previous asset not in $PREV_TAG; skipping"
                return 0
            fi
            if [ "$ext" = "tar.gz" ]; then
                tar -xzf "$prev_file" -C "$prev_extract" || return 0
            else
                unzip -q "$prev_file" -d "$prev_extract" || return 0
            fi
            if [ ! -d "$prev_extract/$base" ]; then
                echo "  $platform: previous package layout mismatch; skipping"
                return 0
            fi
            local count
            count="$(python3 "$ROOT/tools/make_delta_package.py" \
                "$prev_extract/$base" "$stage_dir" "$delta_stage" \
                "$force_exe")"
            if [ "$count" -le 0 ]; then
                echo "  $platform: no changed files; skipping delta"
                return 0
            fi
            local name="shadowrun-native-${platform}-delta-${PREV_TAG}-to-${VERSION}.${ext}"
            if [ "$ext" = "tar.gz" ]; then
                tar -czf "$ASSETS_DIR/$name" -C "$delta_parent" "$base"
            else
                (cd "$delta_parent" && zip -qr -X "$ASSETS_DIR/$name" "$base")
            fi
            echo "  $platform: $name ($count entries)"
        }
        make_delta linux-x86_64 shadowrun-native-linux-x86_64.tar.gz \
            tar.gz "$LINUX_DIR" srrun_native
        make_delta windows-x86_64 shadowrun-native-windows-x86_64.zip \
            zip "$WIN_DIR" srrun_native.exe
        make_delta macos-universal shadowrun-native-macos-universal.zip \
            zip "$MAC_DIR" srrun_native
    else
        echo "== Skipping delta packages (no previous release tag) =="
    fi
else
    echo "== Skipping delta packages (--skip-deltas) =="
fi

python3 - "$ASSETS_DIR" <<'PY'
import hashlib, os, sys
directory = sys.argv[1]
names = sorted(n for n in os.listdir(directory)
               if os.path.isfile(os.path.join(directory, n))
               and n != "SHA256SUMS.txt")
with open(os.path.join(directory, "SHA256SUMS.txt"), "w") as out:
    for name in names:
        h = hashlib.sha256()
        with open(os.path.join(directory, name), "rb") as f:
            for chunk in iter(lambda: f.read(1 << 20), b""):
                h.update(chunk)
        out.write(f"{h.hexdigest()}  {name}\n")
PY

echo "== Release assets =="
ls -lh "$ASSETS_DIR"
cat "$ASSETS_DIR/SHA256SUMS.txt"

if [ "$SKIP_PACKAGE_CHECK" -eq 0 ]; then
    echo "== Package smoke checks =="
    unzip -tq "$ASSETS_DIR/shadowrun-native-windows-x86_64.zip" >/dev/null
    unzip -tq "$ASSETS_DIR/shadowrun-native-macos-universal.zip" >/dev/null
    tar -tzf "$ASSETS_DIR/shadowrun-native-linux-x86_64.tar.gz" >/dev/null
    tar -tzf "$ASSETS_DIR/shadowrun-native-linux-x86_64.tar.gz" \
        > "$STAGE/linux-files.txt"
    grep -qx "shadowrun-native-linux-x86_64/.sr-update-manifest" \
        "$STAGE/linux-files.txt"
    unzip -Z1 "$ASSETS_DIR/shadowrun-native-windows-x86_64.zip" \
        > "$STAGE/windows-files.txt"
    grep -qx "shadowrun-native-windows-x86_64/.sr-update-manifest" \
        "$STAGE/windows-files.txt"
    unzip -Z1 "$ASSETS_DIR/shadowrun-native-macos-universal.zip" \
        > "$STAGE/macos-files.txt"
    grep -qx "shadowrun-native-macos-universal/.sr-update-manifest" \
        "$STAGE/macos-files.txt"
    for delta in "$ASSETS_DIR"/*-delta-*; do
        [ -e "$delta" ] || continue
        case "$delta" in
            *.tar.gz)
                tar -tzf "$delta" >/dev/null
                tar -tzf "$delta" > "$STAGE/delta-files.txt"
                grep -q '/\.sr-update-manifest$' "$STAGE/delta-files.txt"
                ;;
            *.zip)
                unzip -tq "$delta" >/dev/null
                unzip -Z1 "$delta" > "$STAGE/delta-files.txt"
                grep -q '/\.sr-update-manifest$' "$STAGE/delta-files.txt"
                ;;
        esac
    done
    if [ -f "$ROOT/Shadowrun (USA).sfc" ]; then
        check_dir="$STAGE/linux-check"
        rm -rf "$check_dir"
        mkdir -p "$check_dir"
        tar -xzf "$ASSETS_DIR/shadowrun-native-linux-x86_64.tar.gz" \
            -C "$check_dir"
        (cd "$check_dir/shadowrun-native-linux-x86_64" && \
            timeout 20 env LD_LIBRARY_PATH="$PWD/lib" \
            ./srrun_native --headless --rom "$ROOT/Shadowrun (USA).sfc" \
            --frames 3 --native >/dev/null)
    else
        echo "ROM not present; skipping packaged Linux headless smoke test"
    fi
    file "$WIN_DIR/srrun_native.exe"
    file "$MAC_DIR/srrun_native"
    for archive in "$ASSETS_DIR"/*; do
        [ "$(basename "$archive")" = "SHA256SUMS.txt" ] && continue
        base="$(basename "$archive")"
        expected="$(awk -v b="$base" '$2 == b {print $1}' \
            "$ASSETS_DIR/SHA256SUMS.txt")"
        actual="$(sha256sum "$archive" | awk '{print $1}')"
        [ -n "$expected" ] && [ "$expected" = "$actual" ] || {
            echo "checksum verification failed for $base" >&2; exit 1; }
    done
    echo "Package checks passed."
fi

cat <<EOF

Release $VERSION packages are ready in release-assets/.
Next steps (see docs/RELEASING.md):
  git add -f release-assets
  git commit -m "Release $VERSION assets"
  git tag -a $VERSION -m "Shadowrun Native $VERSION"
  git push origin main
  git push origin $VERSION
EOF

