#!/usr/bin/env bash
# Install a menu entry and Desktop shortcut that launch Shadowrun (Native) with
# the packaged Shadowrun icon. Works both from the source checkout
# (packaging/linux/install-desktop-shortcut.sh) and from a release package root
# (install-desktop-shortcut.sh).
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
if [ -x "$HERE/play_native.sh" ]; then
    ROOT="$HERE"
    LAUNCH="$ROOT/play_native.sh"
elif [ -x "$HERE/../../tools/play_native.sh" ]; then
    ROOT="$(cd "$HERE/../.." && pwd)"
    LAUNCH="$ROOT/tools/play_native.sh"
elif [ -x "$HERE/../tools/play_native.sh" ]; then
    ROOT="$(cd "$HERE/.." && pwd)"
    LAUNCH="$ROOT/tools/play_native.sh"
else
    echo "Could not find play_native.sh beside this script or in the source checkout." >&2
    exit 1
fi

ICON="$ROOT/enhanced/Shadowrun Icon.png"
if [ ! -f "$ICON" ]; then
    echo "Missing launcher icon: $ICON" >&2
    exit 1
fi

APPS_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/applications"
DESKTOP_DIR=""
if command -v xdg-user-dir >/dev/null 2>&1; then
    DESKTOP_DIR="$(xdg-user-dir DESKTOP 2>/dev/null || true)"
fi
if [ -z "$DESKTOP_DIR" ] || [ "$DESKTOP_DIR" = "$HOME" ]; then
    DESKTOP_DIR="$HOME/Desktop"
fi

mkdir -p "$APPS_DIR" "$DESKTOP_DIR"

write_entry() {
    local out="$1"
    cat >"$out" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=Shadowrun (Native)
Comment=Play Shadowrun (USA) with the native SNES port
Exec="$LAUNCH"
Path=$ROOT
Icon=$ICON
Terminal=false
Categories=Game;
StartupNotify=true
EOF
    chmod +x "$out"
}

APP_ENTRY="$APPS_DIR/shadowrun-native.desktop"
DESKTOP_ENTRY="$DESKTOP_DIR/Shadowrun Native.desktop"
write_entry "$APP_ENTRY"
write_entry "$DESKTOP_ENTRY"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$APPS_DIR" >/dev/null 2>&1 || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    :
fi

echo "Installed application launcher: $APP_ENTRY"
echo "Installed desktop shortcut:     $DESKTOP_ENTRY"
echo "Icon:                           $ICON"
