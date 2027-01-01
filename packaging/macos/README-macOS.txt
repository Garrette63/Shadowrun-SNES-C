Shadowrun (USA) SNES - Native Port (macOS)
==========================================

This package contains a universal macOS executable (Intel x86_64 and Apple
Silicon arm64, macOS 11 Big Sur or newer). SDL2 is linked statically, so no
extra libraries need to be installed.

Quick start
-----------
1. Put your legally obtained Shadowrun (USA).sfc ROM beside this file, or use
   the launcher's Extract ROM Data option to select it.
2. Double-click `play_native.command` (or run `./srrun_native --frames 0 --native`
   in Terminal).
3. If macOS Gatekeeper blocks the downloaded app, right-click
   `play_native.command` and choose Open, or run:
     xattr -dr com.apple.quarantine .
   The executable and launcher are ad-hoc signed, not notarized.

The full feature guide is in README.md / README.txt. Third-party licenses are
in licenses/.
