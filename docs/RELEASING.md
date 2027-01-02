# Releasing Shadowrun Native

This is the release checklist for the strict native port.  The whole build,
verification, cross-compile, packaging, and checksum step is automated by
`tools/release_native.sh`.

## Release assets

| Platform | Asset | Notes |
|---|---|---|
| Linux x86_64 | `shadowrun-native-linux-x86_64.tar.gz` | Bundles `srrun_native`, `libSDL2-2.0.so.0`, launcher/shortcut scripts, shaders, enhanced assets, licenses, README |
| Windows x86_64 | `shadowrun-native-windows-x86_64.zip` | Self-contained `srrun_native.exe` with SDL2 linked statically; includes Windows shortcut scripts, shaders, enhanced assets, licenses, README |
| macOS universal | `shadowrun-native-macos-universal.zip` | Intel x86_64 + Apple Silicon arm64; macOS 11+; SDL2 linked statically; includes `play_native.command`, `README-macOS.txt`, shaders, enhanced assets, licenses, README |
| Delta updates | `shadowrun-native-<platform>-delta-<prev>-to-<version>.<ext>` | Optional changed-files-only packages built from the previous release tag; launcher UPDATE NOW prefers them when the local version matches, otherwise falls back to the full package |
| Checksums | `SHA256SUMS.txt` | SHA-256 of every archive; published with the release |

The GitHub release itself is created by `.github/workflows/publish-release.yml`
when a `v*` tag is pushed.  The workflow uploads everything in
`release-assets/` and generates release notes from commits.

## Prerequisites

- The legally obtained ROM at `Shadowrun (USA).sfc` in the repo root (or set
  `ROM=/path/to/Shadowrun (USA).sfc`).
- Linux build tools: `gcc`, `cmake`, `make`, `python3`, `sdl2-config`, `zip`,
  `tar`, `curl`, `unzip`.
- Rust (for `rust-lld`, the Mach-O linker used by the macOS cross build).  If
  `rust-lld` is elsewhere set `RUST_LLD=/path/to/rust-lld`.
- Cross-toolchain inputs (Zig 0.14.1, macOS 11.3 SDK, SDL2 2.32.10 source and
  MinGW development package).  Fetch and cache them once:

  ```bash
  bash tools/fetch_cross_toolchains.sh
  ```

  By default they live in `/tmp/tooling` (wiped on reboot).  For faster future
  releases keep the cache somewhere persistent:

  ```bash
  export TOOLCHAIN_DIR="$HOME/.cache/shadowrun-toolchains"
  bash tools/fetch_cross_toolchains.sh
  ```

  Keep the same `TOOLCHAIN_DIR` exported for `tools/release_native.sh`.

## One-command release build

1. Make sure the feature/version source changes are committed on `main`
   (release-assets are separate commits; see below).
2. Optionally run the release script with an explicit tag version, or omit it
   and let it increment the latest tag's patch number:

   ```bash
   bash tools/release_native.sh v1.0.35
   # or: bash tools/release_native.sh   # latest tag + 1 patch
   ```

What the script does:

1. Exports `SHADOWRUN_VERSION=<version>`, runs `tools/phase9_native.sh` to
   regenerate the native sources, rebuild `build/srrun_native`, and verify all
   five strict native scenarios with zero fallback.
2. Stages Linux, Windows, and macOS packages under `work/release-stage/`.
   - Windows is cross-compiled by `tools/build_windows_native.sh`: Zig builds
     `libsnesrecomp.a`, the game objects are compiled, and the executable is
     linked with static SDL2 plus Win32 system libraries.
   - macOS is cross-compiled by `tools/build_macos_native.sh`: static SDL2 and
     `libsnesrecomp.a` are built for x86_64 and arm64 with Zig, linked with
     Rust's `rust-lld -flavor darwin` and `-adhoc_codesign`, then merged into a
     universal Mach-O with `tools/macho_universal.py`.
     - SDL2 builds are cached under `work/build/macos/` between releases.
     - `tools/zig_compiler_rt.py` finds Zig's target-specific compiler-rt
       archive in its cache for the direct `rust-lld` link.
3. Writes a `.sr-update-manifest` SHA-256 file list into each staged package,
   then creates `release-assets/shadowrun-native-{linux-x86_64.tar.gz, windows-x86_64.zip, macos-universal.zip}`
   and regenerates `release-assets/SHA256SUMS.txt`.
4. Builds delta update packages from the previous release tag when its assets
   are available in git: each delta contains only files that changed or are new
   (plus the executable, the new `.sr-update-manifest`, and a
   `.sr-update-removes` list for deleted files).
5. Runs package checks: archive integrity (including deltas), manifest presence,
   Windows/Mac executable `file` checks, checksum verification, and a headless
   smoke run of the packaged Linux binary against the ROM.

Useful variants while debugging:

```bash
# Reuse the current build/srrun_native (no phase9 run)
bash tools/release_native.sh v1.0.35 --skip-verify
# Only re-package Linux (skip cross builds)
bash tools/release_native.sh v1.0.35 --skip-verify --skip-windows --skip-macos
# Skip delta packages
bash tools/release_native.sh v1.0.35 --skip-deltas
# Rebuild just one platform
VERSION=v1.0.35 bash tools/build_windows_native.sh
VERSION=v1.0.35 bash tools/build_macos_native.sh
```

## Delta update packages

For each platform, `tools/release_native.sh` extracts the previous release's
full package from `git show <prev-tag>:release-assets/<archive>` and compares it
with the newly staged package. Files whose contents or executable bit differ,
new files, and the platform executable are copied into a delta staging tree;
removed files are listed in `.sr-update-removes`. The delta is archived with the
same format as the full package:

```text
shadowrun-native-linux-x86_64-delta-v1.0.32-to-v1.0.35.tar.gz
shadowrun-native-windows-x86_64-delta-v1.0.32-to-v1.0.35.zip
shadowrun-native-macos-universal-delta-v1.0.32-to-v1.0.35.zip
```

Each package (full or delta) contains a `.sr-update-manifest` listing the
SHA-256 hash of every program/content file; saves, `smk_config.ini`,
`extracted_data/`, `savestates/`, logs, ROMs, and updater control files are
excluded. `tools/make_update_manifest.py` writes it during release staging.

At update time, `version_update.c` looks for the delta asset matching the
running build version and the latest release version in the GitHub release JSON
before falling back to the full package. Before quitting, the updater checks the
staged delta files and every unchanged file in the existing installation
against the new manifest. The detached update script then backs up files to be
replaced or removed, applies the update, and re-verifies the complete installed
tree after copying. If any file is missing or mismatched, the script restores
the backups (and removes newly added files) so the old installation remains
intact. Player files (`saves/`, `smk_config.ini`, `extracted_data/`, `savestates/`,
`shadowrun.log`, and ROMs) are validated as forbidden paths in manifests and
removal lists, stripped defensively from staged content, and skipped during
copy/rollback, so they are never overwritten or deleted. Delta support only
benefits clients whose updater already contains this logic: older clients will
continue to download the full package, and a version with no matching delta
falls back to the full package automatically.

## Version bumps

The release script pins the version with `SHADOWRUN_VERSION`, but keep the
fallbacks in sync so a clean checkout also shows the right launcher version:

- `third_party/snesrecomp/CMakeLists.txt` — fallback `vX.Y.Z`
- `third_party/snesrecomp/include/snesrecomp/version_update.h` — fallback
  `SHADOWRUN_VERSION`
- `README.md` — example launcher build version (`NATIVE BUILD VX.Y.Z`)
- `docs/RELEASING.md` — example commands if you want them current

`tools/phase9_native.sh` passes `-DSHADOWRUN_VERSION="${SHADOWRUN_VERSION:-}"`
so a stale CMake cache cannot pin an old version.

## Commit, tag, and publish

Once `tools/release_native.sh` reports success:

```bash
git add -f release-assets
git commit -m "Release v1.0.35 assets"
git tag -a v1.0.35 -m "Shadowrun Native v1.0.35"
git push origin main
git push origin v1.0.35
```

`release-assets/` is intentionally ignored by `.gitignore`; `git add -f` adds
only the release-tag commit assets.  The pushed tag triggers
`.github/workflows/publish-release.yml`, which deletes any existing release for
the same tag and publishes a new GitHub release titled
`Shadowrun SNES Native Port vX.Y.Z` with the assets and generated notes.

Verify the published release:

```bash
git show v1.0.35:release-assets/SHA256SUMS.txt
curl -s https://api.github.com/repos/Garrette63/Shadowrun-SNES-C/releases/latest \
  | python3 -c 'import sys,json; d=json.load(sys.stdin); print(d["tag_name"]); print("\n".join(a["name"] for a in d["assets"]))'
```

If the workflow or an asset needs redoing, prefer fixing forward with a new
patch tag.  To redo the same tag: delete the remote tag, amend/re-tag locally
(`git tag -fa vX.Y.Z -m "Shadowrun Native vX.Y.Z"`), and push it again; the
workflow replaces the existing GitHub release.

## Package contents

- **Linux**: `srrun_native`, `play_native.sh`,
  `install-desktop-shortcut.sh`, `lib/libSDL2-2.0.so.0`, `licenses/`,
  `shaders/`, `enhanced/`, `README.md`, `README.txt`.
- **Windows**: `srrun_native.exe`, `play_native.bat`, `launch-hidden.vbs`,
  `create-shortcut.cmd`, `create-shortcut.ps1`, `licenses/`, `shaders/`,
  `enhanced/`, `README.md`, `README.txt`.  SDL2 is static; no DLLs needed.
- **macOS**: `srrun_native` (universal), `play_native.command`,
  `README-macOS.txt`, `licenses/`, `shaders/`, `enhanced/`, `README.md`,
  `README.txt`.  SDL2 is static; slices are ad-hoc signed but not notarized,
  so macOS Gatekeeper may require right-click → Open the first time.

## Troubleshooting

- **`missing work/gen/...`**: run `bash tools/phase9_native.sh` first (needs the
  ROM); the release script does this automatically unless `--skip-verify`.
- **`missing Zig` / `missing macOS SDK` / `missing SDL2`**: run
  `bash tools/fetch_cross_toolchains.sh` with the same `TOOLCHAIN_DIR`.
- **`rust-lld not found`**: install Rust or set `RUST_LLD` to the path of
  `rust-lld` (usually `$(rustc --print sysroot)/lib/rustlib/<host>/bin/rust-lld`).
- **`no cached compiler_rt archive`**: compile any trivial object with
  `zig cc -target x86_64-macos.11.0` / `aarch64-macos.11.0`, or point
  `ZIG_COMPILER_RT_X86_64` / `ZIG_COMPILER_RT_ARM64` at an archive.
- **Wrong version in binary**: inspect with `strings build/srrun_native
  | grep '^v[0-9]'`; re-run with a clean `third_party/snesrecomp/build` or via
  `tools/release_native.sh`, which always exports `SHADOWRUN_VERSION`.
- **macOS package won't open**: right-click `play_native.command` → Open, or
  `xattr -dr com.apple.quarantine <folder>`; the binary is ad-hoc signed, not
  notarized.

