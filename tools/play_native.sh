#!/usr/bin/env bash
# Launch the strictly native Shadowrun build (windowed, live keyboard/gamepad input).
# Shows the native launcher first: Continue / Start Game / Load Game / Options / Controls / About / Quit.
# Continue (startup launcher only) loads the most recently written save slot.
# Pass --no-launcher to skip the launcher (or set SMK_NO_LAUNCHER=1).
# Also accepts srrun options such as --load-slot N.
# Keys (default): W/A/S/D=D-pad  Tab=Start  LeftCtrl=Select  Q=L  E=R
# (B/Y/A/X keyboard slots are unbound by default; use mouse or a gamepad)
# In the in-game title/main menu, Arrow keys + Enter always work as a fallback
# in addition to the configured controls (only on that screen).
# During the initial company screens/opening cinematic, the configured Start
# binding (keyboard or gamepad, including after rebinding) skips immediately;
# Enter (when not rebound to another P1 action) or a mouse click are fallbacks
# that skip/advance the intro toward the title/main menu faster.
# F5 = quick save (cycles quick slots 1-2-3), F9 = quick load (most recent).
# Escape opens the pause menu (Resume / Save Game / Load Game / Options / Controls / About / Quit).
# Speed tiers: F1 = 1X   F2 = 2X   F3 = 3X (Options also has clickable 1X/2X/3X buttons).
# Live play also uses a 2x CPU clock boost so busy scenes keep their full 60 Hz
# update rate instead of hardware-accurate slowdown (SMK_FULL_SPEED=0 disables).
# Mouse: in-game cursor follows the mouse during field play; left click = Select/Confirm/Fire
# (plus hand action on targets), right click = toggle hand/weapon cursor mode; Jake stands still while aiming.
# Clicking a nearby ground Nuyen pile skips the context menu and picks it up directly.
# In field gameplay the mouse wheel or middle-click readies the selected magic: the magic
# targeting cursor appears and follows the mouse; left click casts, right click cancels.
# In a scripted Use-on/Give-to item-target state, the cursor shows the item graphic;
# right click cancels the action and returns to the normal hand cursor.
# In game menus/dialogue choices: hover a row = move selection, left click = select/confirm the row under the pointer, wheel = move selection up/down, right click = back/cancel.
# Choosing Cast spell on a companion opens the spell list, and choosing a spell raises the magic targeting cursor.
# In the field action context menu, R (E / right shoulder) uses the shortcut shown next to the entry: Open/Close doors and Talk to NPCs (Talk <R>).
# In the status Items action menu, R likewise activates the item's Give/Use row (Give <R> / Use <R>), matching Examine <L> on L (Q).
# Launcher/pause menu pages support wheel scrolling, left-click activation and right-click Back.
# Options -> Mouse Aim toggles the whole mouse-control layer (persisted as mouse_aim= in smk_config.ini).
# Options -> Wide View toggles extra world columns with native 256 centered (persisted as wide_view=).
# Save slots: 10 free slots live only in a dedicated saves/ folder inside the
# game directory (for the source checkout, <repo>/saves/), resolved from the
# executable directory. Old savestates/ and per-user save folders are ignored.
# Each slot keeps its previous copy in the save folder's backups/ subfolder,
# and corrupt primary states load from backups.
# F5 quick-saves to 3 cycling quick slots (quick_01..03), F9 loads the newest
# quick save. All 13 slots appear in the Save Game / Load Game browser.
# ROM data is cached in extracted_data/ after launcher Extract ROM Data; when
# present it is loaded instead of the ROM file (SMK_USE_ROM=1 forces the ROM).
# Extract ROM is available only on the startup launcher, not the in-game pause menu.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
if [ ! -x build/srrun_native ]; then
  echo "build/srrun_native not found. Run: bash tools/phase9_native.sh" >&2
  exit 1
fi
exec ./build/srrun_native --rom "$ROOT/Shadowrun (USA).sfc" --frames 0 --native "$@"
