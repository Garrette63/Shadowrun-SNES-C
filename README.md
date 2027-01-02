# Shadowrun (USA) SNES — Native Decomp / Port

This project decompiles and reimplements the SNES game *Shadowrun (USA)* as a native C
port built on the vendored `snesrecomp` toolkit (`third_party/snesrecomp`).

The ROM `Shadowrun (USA).sfc` is required locally and is not committed. The
enhanced soundtrack and launcher artwork/theme/icon are included under `enhanced/`
(`enhanced/Soundtrack/`, `enhanced/Launcher Logo.png`, `enhanced/Launcher Theme`,
`enhanced/Shadowrun Icon.png`, `enhanced/Shadowrun Icon.ico`).
Start Game in the startup launcher is enabled only after Extract ROM Data has
created `extracted_data/` with its ROM bank files.

## Supported target: strict native build

**Only the strict native version is supported for ongoing work.**

Release packaging (Linux, Windows, and macOS universal) and the full
verification/publish checklist are documented in
[`docs/RELEASING.md`](https://github.com/Garrette63/Shadowrun-SNES-C/blob/main/docs/RELEASING.md).

- Build and verify everything:

  ```bash
  bash tools/phase9_native.sh
  ```

  This regenerates the lifted routines (`work/gen/game_gen_native.c`), the flat native
  script VM (`work/gen/vm_gen.c`), the registration table, and `build/srrun_native`, then
  verifies strict native framebuffer parity (zero interpreter fallback) across all
  scripted scenarios:

  | Scenario | Frames |
  |---|---:|
  | `boot_to_gameplay` | 5,800 |
  | `boot_to_newgame` | 3,000 |
  | `title_cursor_down` | 2,400 |
  | `gameplay_extended` | 10,000 |
  | `gameplay_fuzz2` | 14,000 |

- Play the native build (windowed, launcher + pause menu, keyboard/gamepad input):

  ```bash
  bash tools/play_native.sh
  ```

  or directly:

  ```bash
  ./build/srrun_native --rom "Shadowrun (USA).sfc" --frames 0 --native
  ```

  **Desktop/Start Menu shortcuts with the Shadowrun icon:** on Linux run
  `bash packaging/linux/install-desktop-shortcut.sh`; it creates a desktop
  entry in `~/.local/share/applications/shadowrun-native.desktop` plus a
  Desktop shortcut, both using `enhanced/Shadowrun Icon.png`. In a Linux
  release package the same script is at the package root as
  `install-desktop-shortcut.sh`. Windows release packages include
  `enhanced/Shadowrun Icon.ico`, `launch-hidden.vbs`, and `create-shortcut.cmd`
  (or run `powershell -NoProfile -ExecutionPolicy Bypass -File .\create-shortcut.ps1`)
  to create Desktop and Start Menu shortcuts without leaving a console window
  open. macOS release packages include a universal (Intel + Apple Silicon)
  `srrun_native` executable and an executable `play_native.command` launcher;
  see `README-macOS.txt` in the package for Gatekeeper/first-run notes. The game
  window also uses the icon when `enhanced/Shadowrun Icon.png` is available.

  Save slots live only in a dedicated `saves/` folder inside the game
  directory (for a source checkout, `<repo>/saves/`; for a release package, the
  package root's `saves/`), resolved from the game executable's directory rather
  than the launch working directory. No saves are read or copied from legacy
  `savestates/` folders or old per-user locations (Linux
  `~/.local/share/shadowrun-native/saves` / `$XDG_DATA_HOME`; Windows
  `%APPDATA%/ShadowrunNative/saves`), and the external `SHADOWRUN_SAVE_DIR`
  override is ignored. Each slot has `slot_01..10` free slots plus
  `quick_01..03` rotating quick-save slots, each with `.state`, `.png`, and
  `_thumb.bmp`. The previous copy of every slot is kept in the save directory's
  `backups/` subfolder (for example `slot_02.state.bak`); saves are written
  atomically and loading a missing or corrupt primary state automatically falls
  back to that backup. Headless / scripted verification runs keep the local
  `savestates/` folder. **F5** quick-saves to the next cycling
  quick slot (1 → 2 → 3 → 1); **F9** loads
  the most recently written quick save, with a confirmation message shown in
  the bottom-left of the game view. All three quick slots appear at the top of
  the Save Game / Load Game browser alongside the ten free slots. Quick slots
  are managed only by F5 and cannot be manually overwritten from Save Game; the
  Save Game selector starts on `SLOT 01`, while Load Game can load any quick
  slot.
  The startup launcher's top entry, **Continue**, loads the most recently
  written save slot (free slot or quick slot, whichever was saved last) when
  activated, and is the default selection when a save exists. It is disabled
  until a save exists and extracted ROM data is available. The in-game pause
  menu keeps **RESUME GAME** at the top and also provides **LOAD MOST RECENT**
  directly below it, using the same latest-save loader; it is disabled when no
  saves exist.
  The launcher uses the artwork in `enhanced/Launcher Logo.png` as its main
  header and streams `enhanced/Launcher Theme` as looping startup-launcher music;
  it stops when the game starts and does not play in the in-game pause menu.
  Moving between launcher menu entries plays a short, quiet UI tick (also when
  hovering/clicking menu entries); it follows **Options → SOUND VOL** and works
  even when the launcher music is off.
  A small **MUSIC ON / MUSIC OFF** toggle sits in the lower-left corner of the
  startup launcher (click it or press **M**).
  The launcher shows the build version in its lower-right corner (for example
  `NATIVE BUILD V1.0.35`), matching the GitHub release tag the binary was built
  from (the About page shows the same build version). The build configuration
  derives this from the repository tag, and a release build made before its tag
  exists can pin it with `SHADOWRUN_VERSION=vX.Y.Z bash tools/phase9_native.sh`.
  At launcher startup a one-time background check reads the latest release from
  the project's GitHub page; when a newer release exists, an orange
  **UPDATE AVAILABLE** link (with the new version) appears directly above the
  build version; when a successful check confirms the build is current,
  **UP TO DATE** appears in the same spot. Clicking the update link opens a
  small dialog offering **RELEASE PAGE** (opens the release in the default
  browser) or **UPDATE NOW**. UPDATE NOW prefers a delta update package for the
  current platform and version when the release provides one, so only changed
  or new files are downloaded and replaced; otherwise it downloads the full
  package. Release packages include a `.sr-update-manifest` of SHA-256 hashes;
  the updater verifies the staged files and unchanged local files before
  quitting, then re-verifies the complete installation after copying and
  automatically rolls back if anything is missing or does not match. Either
  way it replaces only program files and restarts the game; `saves/`,
  `smk_config.ini`, `extracted_data/`, `savestates/`, logs, and ROMs are left
  untouched. In a source checkout, **UPDATE NOW** replaces only the built
  executable. Offline or failed checks show only the build version, and
  `SMK_NO_UPDATE_CHECK=1` disables the check.
  Moving and animated field sprites are rounded to the nearest displayed pixel
  during scrolling so diagonal/subpixel movement does not alternate by 1px
  against the floor (idle sprites still follow the background scroll exactly).
  This smooths Kitsune's walk and other moving/attacking actors without changing
  sprite art; `SMK_SPRITE_ROUND=0` disables it for A/B testing.

  **Enhanced Soundtrack** replaces matched in-game SPC music with the MP3s in
  `enhanced/Soundtrack/`, selected from **Options → Enhanced Music** (default
  ON when those files are present; persisted as `enhanced_music=1/0` in
  `smk_config.ini`). It intercepts the game's SPC command-4 music starts
  (leaving sound-effect commands alone) and keeps the SPC music sequence
  running for the driver's cutscene/menu beat-sync signals while muting only
  the music-owned DSP voices and software-mixing the MP3 in their place; menu
  and fight sound effects stay audible. Each of the 14 MP3s is matched to the
  corresponding in-game track:
  - gameplay bank: 1 `Tenth Street`, 2 `Sleazy Bar`, 3 `Ghouls`, 4
    `Seems Familiar...`, 5 `The Cage`, 6 `Gunfight`, 7 `Morgue`, 8
    `The Matrix`, 9 `Funky Conversation`, 10 `Shady Conversation`, 11 `Dead`,
    12 `Uptown`;
  - title/ending bank: 2 `Title screen`, 3 `Ending`.
  The intro `Seattle 2050` track has no enhanced MP3 and keeps the original SPC
  music. Missing files fall back automatically to the original track, the MP3
  loop is software-mixed with the live game audio, and loaded save states pick
  up the matching enhanced track for the current music. Each enhanced MP3 has a
  per-track normalization gain targeting about `-25.6 LUFS` (EBU R128, the
  average loudness of the original SPC soundtrack captures), so all enhanced
  tracks play at a consistent level close to the original game mix; Sleazy Bar
  and The Cage are intentionally boosted 20% (+1.58 dB) above that target.
  **MUSIC
  VOL** scales from that normalized reference. Headless/scripted runs keep
  original audio so verification baselines stay unchanged.
  **Options → ENHANCED SOUND** (default ON, persisted as `enhanced_sound=1/0` in
  `smk_config.ini`) adds a gentle permanent enhancement to the original/default
  SPC game audio only: a small overall level lift (+1.9 dB) plus a low-shelf
  bass boost (+3.8 dB around 180 Hz). The enhanced MP3 soundtrack is mixed after
  this stage, so it is not bass-boosted or double-lifted; SFX and any original
  SPC music (Enhanced Music off / unmatched tracks) get the enhancement.
  While Enhanced Sound is on, large Orc enemies (living sprite art set 0:
  actor kinds `$000A/$0061/$0063/$00D4`) and the large Troll enemy (actor kind
  `$0058`, Troll Decker) get louder, deeper death sounds for that one
  playthrough: the Orc death effect is pitched 20% lower (about four semitones)
  with positioned L/R volume raised 1.5x, while the Troll death effect is
  pitched one octave lower (50%) and raised 1.75x — a bit louder and much
  deeper than the Orcs. Volumes clamp at the voice maximum. Other enemies keep
  the standard death sound, and the temporary APU edits restore immediately
  after the effect starts.
  While Enhanced Sound is on, every firearm shot gets an additional
  damage-scaled punch/bass profile: the three stock gunfire SFX entries
  (heavy class 0, light/pistol class 6, and automatic class 1) are pitched
  and raised in positioned L/R volume according to the firing weapon's stock
  damage byte and item kind. The base damage curve goes from `0.93x` pitch /
  `1.20x` volume at damage 3 to `0.68x` pitch / `1.80x` volume at damage 20,
  and volumes clamp at the 7-bit voice maximum. Per-weapon character then
  distinguishes same-class guns: the Uzi is brighter/tighter (`~1.01x` pitch /
  `1.32x` volume at damage 8, with much less bass than the heavy guns), while
  the pistols spread across characters — Beretta `0.93/1.20`, Zip-Gun
  `1.07/1.08` (bright, light), Colt L36 `0.89/1.26`, Fichetti `0.97/1.28`,
  Viper `0.86/1.46`, and Warhawk `0.80/1.63`. T-250, HK 277, AS-7 and other
  firearms keep the pure damage curve. Only the single marked shot playthrough
  is changed (other sounds using the same SFX entry and all game logic/timing
  stay stock), and the temporary APU edits restore immediately. Set
  `SMK_GUN_SOUND=0` to disable the gunshot profile for A/B comparison; see
  `docs/GUN_SOUND_PROFILES.md` for the SFX IDs, weapon-kind lookup, profiles
  and verification details.
  **Options → MUSIC VOL / SOUND VOL** provide separate 0–100% sliders
  (persisted as `music_volume=` and `sound_volume=` in `smk_config.ini`).
  Music volume controls the enhanced MP3s, the original SPC music when Enhanced
  Music is off or for unmatched tracks, and the startup-launcher theme; Sound
  volume controls sound effects and cutscene/ambient sounds. In the Options page
  drag either slider with the mouse or use Left/Right (5% steps).
  The runtime links no emulator core: SNES WRAM/PPU/DMA/HDMA/APU/input/cartridge
  behavior is provided by the in-tree `src/native_hw` hardware layer, and only
  strict `--native` execution is supported (`srrun` rejects the removed
  emulated/hybrid runtime paths). Older reference binaries and phase docs are
  historical tooling, not linked into `srrun_native`.
  **Extracted ROM data** can be created once from the startup launcher's
  **EXTRACT ROM** entry, which opens the system file picker for selecting a
  `.sfc`/`.smc` image. The entry sits just above **QUIT** and is only available
  on the initial standalone launcher; it is removed completely from the in-game
  pause menu. At launcher startup the extracted-data folder is checked once: if
  valid files are already present, the button is shown green as
  **ROM EXTRACTED!** instead. Extraction validates the Shadowrun title, strips a
  512-byte copier header if present, writes 32 KiB bank files to
  `extracted_data/banks/bank_NN.bin`, and records size/CRC32 in
  `extracted_data/manifest.ini` (gitignored). Once present, the runtime prefers
  this folder over the ROM file, so a later setup can skip the original
  `.sfc`; `SMK_USE_ROM=1` forces the raw ROM for diagnostics, and
  `--rom` may be omitted when extracted data exists.
  Native save contexts are portable across rebuilds of the same ROM: they store
  architectural 65816 CPU/hardware state plus symbolic routine/continuation
  frames keyed by SNES addresses, never host C stacks or ucontext data. A slot
  created by one build loads in a later, differently linked build. Legacy
  version-specific slots made before this format are rejected with a clear
  error.

  **Game speed** can be changed from **Options → Game Speed** using the
  clickable **1X / 2X / 3X** tiers, or globally with **F1 / F2 / F3**. The
  bottom-right corner shows a `SPEED NX` badge only while fast-forwarding
  (2X/3X); enable **Options → Show FPS** to show an `FPS N` badge directly above
  it, or alone in the corner at 1X. Speed is session-only: it starts at 1X and
  resets to 1X when the game is started/restarted or a save state is loaded.
  Headless/scripted runs are unaffected by pacing.

  Default display options are **Window Scale 6**, **Nearest** filtering,
  **Borderless** display, **STRETCH** aspect, and **Integer Scale ON**.

  **Integer Scale** is available from **Options → Integer Scale** (persisted as
  `integer_scale=1/0` in `smk_config.ini`). When enabled, the aspect-corrected
  picture is scaled by the largest whole-number factor that fits the window and
  centered with black borders instead of being smoothly stretched to fill it;
  with **Aspect Ratio → STRETCH** the raw 256/352×224 frame dimensions are
  integer-scaled. If even 1× does not fit, normal aspect fitting is used so the
  picture is never cropped.

  **Wide View** is available from **Options → Wide View** (persisted as
  `wide_view=1/0` in `smk_config.ini`). It renders a 352×224 logical viewport
  (704×448 at the PPU's 2x output): the native 256×224 screen stays centered
  and the extra world columns on both sides are decoded from the game's WRAM
  field-map buffers (`$4684` BG0 / `$7684` BG1). Fixed HUD/UI layers and
  centered menus/panels remain anchored to the centered native viewport, while
  field popup text boxes anchored to the native left/right margins move to the
  corresponding Wide View corner: pointer target-name labels and right-aligned
  notices hug the wide bottom-right corner, while Examine/thought responses,
  item prompts and bottom key notices hug the wide bottom-left corner with
  their relative indentation preserved (top-left "Too far" notices stay near
  the top-left corner). Wide View popups are redrawn with a compact border and
  an 8-pixel corner margin, so they are smaller than the native boxes while
  their pixel-font text stays at native 1:1 resolution; the Examine and
  mouse-over boxes share the same bottom edge and sit neatly close to the
  corners. This covers all active popup shapes, including multiple simultaneous
  scripted text boxes. During screen
  transitions, the
  original bordered SNES viewport frame and its panel fill are rendered black
  instead of flashing the native border. Scripted dialogue/choice screens and
  the Enter/Start status menu keep their native border frames and panel fill
  in the centered viewport. While Wide View is active, mouse targeting works
  across the entire 352×224 viewport, including the extra 48-pixel margins on
  both sides: enemies there acquire the target reticle and can be fired on, and
  companions/runners there can be clicked for their context menus. Wide View is
  on by default; when disabled, output and verification hashes remain the
  original 512×478 native mode.

  **Recruited-runner HUD**: while hired shadowrunners are in Jake's party, a
  live overlay shows up to five runners in a compact column at the top-right of
  the game picture, starting directly beneath the player's health bar and
  stacking additional runners below the first. In Wide View the native field
  health bar, the player mana bar and the runner column are pulled into a
  compact top-right placement (5 logical pixels from the top and right edges of
  the 352×224 viewport); with Wide View off they align to the native 256×224
  picture's health bar and right edge. Each slot uses the same black box and
  one-logical-pixel grey outline as the player's health bar, and shows the
  runner's square portrait (14.4 logical px, 20% smaller than the earlier HUD
  pass; decoded from the ROM's per-character 64×64 4bpp portrait graphics and
  15-colour palettes, the same art the game's status screen uses), a red health
  bar (current health from the character record over the maximum from the
  character's stat block), a blue mana bar (current mana from the game's
  per-character mana pool over Magic × 10, matching the status screen), and a
  white depleting stay bar (`$7E:2DF8` per spawn slot; its initial value is the
  runner's script-supplied base `B` plus `floor(B / 8) × Leadership`, where
  Leadership is the Skill Software byte at `$7E:3C05`; command `0x78` at
  `$80:A173` computes it and command `0xBF` at `$80:855E` decrements it when a
  scripted time block completes — it is an event-driven counter, not a
  per-second clock, so idle/free-roam play does not change it).
  Nothing is drawn when no runners are active. The entire overlay (runner
  panels and player mana bar) also hides whenever the game's own health bar is
  hidden — dialogue windows, menus and screen transitions. It follows the HUD
  routine's visibility test (`$7E:1D7D` nonzero and bit 15 of `$7E:2DE6`
  clear), hides while a full-screen game panel is open (`$7E:1F7E`/`$7E:1F7F`),
  while the display is forced blank or anywhere in a fade (brightness below the
  normal 15), and in Wide View whenever the field map is not valid or a Wide
  View UI panel is covering the screen, so the overlay and player mana bar stay
  hidden through centered/black screen transitions. It also hides when the
  health bar's own BG2 tiles are no longer present (dialogue/menu windows drawn
  over the HUD replace the bar tiles). In Wide View the compact top-right
  health bar is reconstructed from the game's max/current-health WRAM values
  (the same tiles `$81AEDB` draws) rather than copied from the live BG2
  tilemap, so a dialogue or choice window that overwrote part of the native
  bar can no longer leave the relocated bar clipped or garbled; the old native
  bar tiles are still hidden so windows sharing the BG2 tilemap keep their
  corners and borders attached. Relocated popup boxes also blank their old
  native rectangles only where no other still-native window sits on top, so a
  moved dialogue cannot punch holes in a simultaneous centered confirmation
  box. In addition, once Jake has at
  least one point in his Magic attribute, the overlay draws a blue player mana
  bar directly beneath the player's health bar: same width and grey outline as
  the health bar, half its thickness, filled by current mana (`$7E:3C96`)
  against Magic × 10 (`$7E:3BFB` block byte 1). When Jake has a spell equipped
  in the status-screen Magic menu, a bright vertical marker inside the bar
  shows the mana level remaining after paying that spell's cost. The equipped
  spell's handler script id is at `$7E:3C13` and its known-spell byte pointer
  is at `$7E:3C1A`; the six spell scripts charge `4 + spell byte` (Powerball,
  Heal, Invisibility, Armor, Freeze) or `8 + 2 × spell byte` (Summon Spirit),
  matching command `0xAA` at `$80:8B43`. The marker clamps to the bar interior
  when current mana is below the cost. The mana bar is hidden while Magic is 0,
  and the runner column shifts down to sit beneath it when it appears. The
  overlay is part of the live presentation only: it is drawn above the game
  picture (under the menu/FPS/OSD overlays), is not baked into framebuffer
  screenshots, and headless/scripted verification runs are unaffected.

  **Per-actor corpse variants**: the floating damage-number object is
  `$00A1` / script `$010F` and is deliberately left untouched. The generic
  lying corpse is object kind `$0099` frame 2, spawned with script `$0152` by
  the `$02D1` death path (used by Massive Orc actor types and a few other
  enemies); script `$0090` uses the same kind's frame 0, whose eight facing
  variants are the small blood pool (face 0) and the stock generic lying
  corpse (faces 1-7). Actor type `$1936` / script `$0282` uses frame 1 for the
  animated blood pool. The native layer classifies enemy actor types from the actor
  definition table at `$8D:B031` and maps them in `s_corpse_defs[]` in
  `tools/shadowrun_native.c`. It wraps object spawn (`$80:A7C2`) and image-set
  (`$80:D12C`) commands to record the spawned corpse slot's variant and select
  its frame: every mapped enemy now uses the custom animated frame 1, with
  the hand-authored Massive Orc art for sprite kinds `$000A`/`$0061`/`$00D4`
  and generated lying corpse art for all other enemy sprite kinds. The stock
  blood-pool actor (type `$1936`) is the only other frame-1 user; the wrapper
  redirects it to frame 0 (whose animation tables are identical) and restores
  the frame-1 extent/z values on the object. Variants are
  exposed through `sr_corpse_variant_for_slot` /
  `sr_corpse_variant_for_actor_type`.

  **Enemy corpse artwork**: every enemy that leaves a body now has custom
  animated lying corpse art. The hand-authored 32×16 Massive Orc corpse (art
  set 0) lives in `tools/shadowrun_corpse_art.h`; generated art for the other
  151 distinct enemy sprite art sets (covering all 239 non-empty enemy sprite
  kinds) lives in `tools/shadowrun_enemy_corpse_art.h` and is reproducible
  with `tools/gen_enemy_corpse_art.py`. Actor types are resolved dynamically
  from the actor definition table at `$8D:B031` (with `s_corpse_defs[]` as a
  precomputed fast path), so enemy actor types outside the original 22-kind
  list also get their matching corpse art. Each generated set takes the
  living enemy's available front sprite for face-up and back sprite for
  face-down (falling back to other facing slots for sprites that only have
  four or one direction), rotates it 90° into a horizontal lying pose, and
  scales it down only when needed so the corpse is never larger than the
  living sprite. It builds four glitch stages (clean, light, medium, heavy
  static) per half. Every animation step shows the enemy corpse settling
  through the glitch cycle to the clean resting body, keeping the stock
  `1C 0C` timing. Each death rolls a 50/50 face-up/face-down variant at spawn
  using a per-spawn PRNG (`s_corpse_face_rng`), stored in
  `s_corpse_face_down[slot/2]`. Two horizontal laying directions follow the
  dead actor's facing direction (`$11B4`), each available face-up or
  face-down: dirs 1-4 use the west-facing pose (mirrored cell order plus
  H-flip) and dirs 5,6,7,0 use the east-facing pose, matching the stock
  corpse grouping. South/north-facing deaths deliberately stay horizontal;
  vertical poses were tried and removed because they looked wrong in the
  isometric view. The frame header's palette key is overridden per corpse
  object with the living enemy actor kind's palette key, so the dynamic OBJ
  palette lookup loads the matching enemy palette instead of the generic
  corpse key `$38`. The art set, pose direction, and face variant are also
  stored in the corpse object's unused record-pointer field (`$13C4 + slot`)
  so save states preserve the correct corpse art across reloads and process
  restarts. The shared piece-list slot at `$9B:9BC0` is rewritten per object
  per animation step by a `$80:ABBC` animation wrapper and per object before
  projection/OAM build by a `$80:B1DB` wrapper. Generated tile blocks use
  virtual source bank ranges allocated from free tile-word space; the
  `$81:A914` tile-upload wrapper substitutes them from `s_enemy_corpse_tiles`
  before they reach VRAM, so no extra ROM space is needed. The hand-authored
  orc blocks remain in their existing safe destinations (`$8D:EC80..EF40`,
  `$8D:D600..D680`, `$8A:8080`, `$8D:D700`, `$8A:80C0`, `$95:F380/F700`,
  `$91:B100..B3C0`). The frame header uses the stock lying-corpse bounds
  (zero x/y extents and zero z offset) and the piece-list trailer keeps
  lying-corpse screen bounds, so the corpse sits on the floor and is
  culled/flagged as a decal exactly like the stock corpse animation.
  The stock generic corpse frames 0/2, animated blood-pool frame-1 behaviour
  and `$00A1` damage numbers remain unchanged. Regenerate the art with
  `python3 tools/gen_enemy_corpse_art.py` (do not hand-edit the generated
  header), then validate with `bash tools/phase9_native.sh`. The full
  art/palette/placement workflow and the regeneration/layout-check/validation
  checklist are documented in [`docs/CORPSE_ART.md`](docs/CORPSE_ART.md)
  (section 2.10).

  **Shaders** are available from **Options → Shader** (persisted as
  `shader=<file>` / `shader=none` in `smk_config.ini`). The drop-down lists GLSL
  shaders from the `shaders/` folder in the game directory (working directory or
  beside the executable): single-pass `.glsl`/`.frag` files plus RetroArch
  `.glslp` presets under `shaders/presets/`. Presets support multi-pass chains,
  per-pass `scale_type`/`scale`/`filter_linear`/`float_framebuffer` settings,
  `#pragma parameter` defaults with preset overrides, and RetroArch's
  `PassPrevN`/`Texture`/`Orig` texture uniforms. Shader source is uploaded at the
  logical SNES resolution (352×224 in Wide View) so neighbour taps and pixel-grid
  upscalers such as ScaleFX line up with the original pixels. Shaders run through
  the SDL OpenGL renderer and affect only the game picture; menus, FPS badges,
  toast notifications and the launcher remain unshaded. A public-domain test CRT
  shader is included at `shaders/crt-lottes-fast.glsl`, and the RetroArch
  `scalefx-aa-fast` preset is included at
  `shaders/presets/scalefx-aa-fast.glslp` with its pass shaders (from the
  RetroArch `glsl-shaders` collection, retaining their upstream paths). The
  RetroArch nnedi3 pre-filter combinations are bundled too (as GLSL equivalents
  of the RetroArch `slang-shaders` chains, since the port's shader renderer
  compiles GLSL):
  - `shaders/presets/nnedi3-4x-rgb+crt-hyllian.glslp` — nnedi3-nns32-4x-rgb + CRT Hyllian
  - `shaders/presets/nnedi3-4x-rgb+crt-easymode.glslp` — nnedi3-nns32-4x-rgb + CRT Easymode
  - `shaders/presets/nnedi3-4x-rgb+crt-mattias+scanline4k.glslp` — nnedi3-nns32-4x-rgb + CRT Mattias + scanline (4K TV)

  The combined presets follow RetroArch Append pass-order semantics: nnedi3's
  final resampling pass draws at its input picture size so the CRT preset reads
  the 4x-upscaled image, and the last CRT/scanline pass draws at the viewport.
  Select any of them from **Options → Shader** and choose **NONE** to disable
  shaders.

  WatermelonDS's built-in video-filter shaders are bundled as well (adapted to
  RetroArch-style GLSL from WatermelonDS `ShaderProgramSource.kt`):
  - `shaders/presets/watermelonds-lcd.glslp` — LCD subpixel/scanline grid
  - `shaders/presets/watermelonds-scanlines.glslp` — scanlines
  - `shaders/presets/watermelonds-xbr2.glslp` — Hyllian 2xBR edge smoothing
  - `shaders/presets/watermelonds-hq2x.glslp` — HQ2x smoothing
  - `shaders/presets/watermelonds-hq4x.glslp` — HQ4x smoothing
  - `shaders/presets/watermelonds-quilez.glslp` — smooth texture interpolation (linear input)

  The WatermelonDS shaders live in `shaders/watermelonds/`; the preset wrappers
  apply WatermelonDS's input filtering choice (nearest for LCD/scanlines/xBR/HQ,
  linear for Quilez) and draw at the viewport. Desktop GPU costs vary by shader.

  **HDR** is an **Options → HDR** toggle (default OFF, persisted as `hdr=0/1`)
  that applies a
  moody cinematic color grade to the game picture: low saturation, deepened
  blacks and midtones, cool teal-leaning shadows, warm amber highlights and a
  subtle edge vignette (via the OpenGL post-process pass). It works with or
  without a selected shader, and is applied after the shader pass when both are
  enabled. Human character sprites, Kitsune, and the human portrait skin palette
  are excluded from the HDR grade so their skin colors stay true to the original
  palette.

  **Weather** is an **Options → WEATHER** toggle (default OFF, persisted as
  `weather=0/1`) independent of HDR. When enabled it dims and cools the scene,
  adds warm
  dithered street-lamp pools around detected street lamps, overlays animated
  pixel-art rain streaks and ground splashes anchored to the world scroll, and
  mixes a quiet procedural rain ambience (stereo filtered wash, slow gusts and
  sparse droplet ticks) that follows **Options → SOUND VOL**. Weather works with
  HDR on or off; an OpenGL renderer is required for the visual weather pass.
  HDR by itself no longer enables rain or the rainy lighting—turn on WEATHER
  separately.

  **Sharpening** is an **Options → SHARPEN** toggle (persisted as
  `sharpen=0/1`). When enabled, a **STRENGTH** slider appears directly below it
  (0–100%, default 30%, persisted as `sharpen_level=0..100`); adjust it with
  Left/Right (5% steps) or click/drag the slider with the mouse. It applies an
  unsharp-mask pass in the OpenGL post-process blit, works with or without HDR
  and selected shaders, and can be turned off independently. An OpenGL renderer
  is required for the HDR and sharpening passes.

  **In-game mouse controls** (windowed play; scripted/headless runs are
  unaffected): during field gameplay the targeting cursor is always active and
  follows the mouse, while the keyboard/gamepad D-pad still moves the character
  independently. The default keyboard layout is **W/A/S/D** for the D-pad,
  **Tab** for Start, **Left Ctrl** for Select, and **Q/E** for L/R; the
  B/Y/A/X keyboard slots are unbound by default (mouse and gamepad actions
  cover them). In a field action context menu, **R** (**E** / right shoulder)
  displays and activates the same shortcut as doors: Open/Close and Talk
  (**Talk <R>**). In the status **Items** action menu (after selecting an item),
  **R** likewise displays and activates the item's Give/Use row (**Give <R>** /
  **Use <R>**), just as **L** already does for **Examine <L>**. Pressing R
  directly while targeting a talkable NPC also starts Talk immediately. Left
  click performs the A-button
  Select/Confirm/Fire action
  (and the hand/action-glove confirm when aimed at an interactable target);
  clicking a nearby ground **Nuyen** pile skips the action context menu and
  picks it up directly with the game's Pick Up shortcut (only when the pile is
  within the game's normal interaction range). Right click toggles between the
  hand/interact cursor and the weapon cursor.
  In field gameplay, mouse wheel up opens the status **Items** / use-item list
  (the same list as field Y), and mouse wheel down opens the **Magic** menu for
  equipping spells once the player has at least 1 point in the Magic attribute;
  before that the wheel-down gesture does nothing. Both lists support
  hover/click selection like other game menus. Middle-click casts the currently equipped spell, matching the SNES X
  magic button: the magic targeting cursor appears and follows the mouse, the
  cast runs at the target under it, and the cursor stays ready for another
  cast; left click also casts while the magic cursor is active, and right click
  puts the magic cursor away. Choosing **Cast spell** on a companion opens
  the spell list, and choosing a spell also brings up this magic targeting
  cursor. When a game menu or dialogue choice is up instead of the field cursor,
  hovering a menu row moves the selection, clicking an entry selects/confirms
  that row, the mouse wheel moves the selection up/down, and right click goes
  back/cancels (the game's SNES Select button); the same wheel scrolling works
  in the launcher/pause-menu pages,
  where left click activates an entry and right click goes back. **In the
  in-game title/main menu, the keyboard Arrow keys always move the menu cursor
  and Enter (or keypad Enter) confirms as Start, regardless of custom key or
  gamepad bindings, as a fallback on top of them; this fallback is active only
  on that title/main-menu screen.** During the initial fixed company screens,
  the configured **Start** binding (keyboard or gamepad, including after
  rebinding) skips them immediately; **Enter** (or keypad Enter) and a mouse
  click are additional fallbacks, and the Enter fallback yields if that key is
  rebound to another Player 1 action. During the opening text/cinematic, each
  configured Start press or Enter/click advances or skips toward the title/main
  menu faster. When an inventory item enters its
  **Use on:** or **Give to:** targeting state, the mouse hand cursor stays
  active and follows the pointer; left click selects/confirms the target
  object. During this targeting state the cursor shows the selected item's
  graphic, and **right click cancels the action**, returning to the normal hand
  cursor. While the
  weapon cursor is active Jake stands still to aim and fire. The
  whole mouse-aiming layer can be enabled/disabled from **Options → Mouse Aim**
  (persisted as `mouse_aim=1/0` in `smk_config.ini`); when disabled the game
  uses normal keyboard/gamepad controls and the OS pointer remains visible.
  With mouse aiming enabled the original target-lock cursor drag is suppressed:
  enemies are still targeted for firing/UI, but the cursor stays under the mouse.
  **Options → ASSAULT AUTO** (default ON, persisted as `assault_auto=1/0` in
  `smk_config.ini`) gives the purchasable Assault Rifle (`HK 277 A. Rifle`) and
  Assault Cannon (`AS-7 A. Cannon`) the same automatic firing behavior as the
  Uzi, so holding the fire button — including the held left mouse button while
  the weapon cursor is active — keeps shooting at each weapon's normal fire
  cadence; their damage and range stay unchanged. Turning it OFF restores the
  original heavy single-shot behavior. The purchasable Uzi itself always keeps
  its original automatic kind and the same mouse-held continuous fire.
  **Firearms skill damage bonus** (native port): each raw Firearms skill level
  adds 5% to the equipped firearm's base damage, additive per level, rounded to
  the nearest whole point before the game's damage roll and armor subtraction.
  Unlike the stock accuracy bonus (which starts at skill 3), this applies from
  skill 1 onward. It affects the ranged weapon classes 0/1/2/3/6 only; melee
  attacks are unchanged. The percentage is
  `SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL` in `tools/shadowrun_native.c`; the
  formula, rounding rule, examples, and retuning checklist are recorded in
  `docs/BALANCE_TUNING.md`.

- **Fast menu screens** (windowed/live play): the character/status screen and
  the Select-button menu normally wait one VBlank per VRAM transfer and per
  window-reveal step, taking roughly 1.5–1.7 seconds to open. Scripted
  dialogue screens also wait 61 frames after the portrait fade-in before
  showing their choice list. In live play the port services those menu VRAM
  uploads, the status reveal, and the dialogue choice delay directly instead
  of waiting each frame, so the screens open almost immediately (about 0.25 s
  from the button press, including the remaining game-side decompression) and
  dialogue choices appear with the portrait transition. Headless/scripted
  verification runs (and `SNESRECOMP_PAD_SCRIPT` runs) keep the original frame
  timing so deterministic framebuffer baselines are unchanged;
  `SMK_FAST_UI=1`/`0` forces the fast path on or off for testing.

- **Full-speed live play** (windowed/live play): the original game's NMI-synced
  main loop can need slightly more than one SNES frame in busy scenes (for
  example the crowded Anders building gunfight in save slot 10), so genuine
  hardware timing drops the game's update rate to 30 Hz. In live play the port
  runs the recompiled 65816 CPU at 2x clock while the PPU/NMI/APU frame clock
  stays native, so those scenes complete their per-frame work in time and keep
  the intended 60 Hz update rate; scenes that already fit one frame are still
  paced by the unchanged NMI frame wait. Headless/scripted verification runs
  keep cycle-exact CPU timing so deterministic framebuffer baselines are
  unchanged; `SMK_FULL_SPEED=1`/`0` forces the boost on or off for testing.

- Width-sensitive routines discovered only by static call-graph closure are
  pinned to their real entry M/X state in `tools/routine_overrides.txt`
  (applied by `tools/apply_routine_overrides.py` inside
  `tools/phase9_native.sh`). Do not lift a callee with a different M/X width
  than its actual call site.

- Native implementation details and verification results are in
  `docs/PHASE9.md`, `docs/PHASE10.md`, `docs/PHASE11.md`, and
  `docs/PHASE12.md` (portable native save states).

## Deprecated: emulated and hybrid versions

The emulated and hybrid versions are **deprecated**. They are retained only as
historical/reference material and must not receive feature work, bug fixes, or new
scenarios.

### Emulated (genuine-CPU reference) path

- `build/refrun` (`tools/refrun.c`, LakeSnes genuine CPU) and `build/lrrun`
  (`tools/lrrun.c`, bsnes libretro core).
- Historical pipelines `tools/phase1.sh` and `tools/phase2.sh`.
- Running `build/srrun` without `--native` as a playable/runtime target.

These tools remain internal verification infrastructure: `tools/phase9_native.sh` still
uses the genuine-CPU `build/srrun` path to profile routines and generate the reference
baseline CSVs that the strict native build is checked against. That reference-baseline
use is the only permitted role for the emulated path.

### Hybrid path

- `build/srhybrid`, `tools/phase3.sh`, and `tools/play.sh` (launches `build/srhybrid`).
- `build/srrun --intercept` / `--validate` modes and the
  `gen_intercept_register_all()` / `gen_validate_register_all()` registration hooks.

The hybrid path mixes translated C routines with the genuine 65816 CPU. It is
superseded by the CPU-free native frame driver and flat native script VM.

### Native-only working rule

- New features, fixes, and verification work go to the strict native build
  (`tools/srrun.c` + `third_party/snesrecomp` native dispatch + `tools/autogen_vm.py` /
  `tools/autogen_exact.py` + `tools/phase9_native.sh`).
- Do not extend or repair the emulated or hybrid paths. The only exception is keeping
  the genuine-CPU reference baseline generation in `tools/phase9_native.sh` working so
  native parity can be verified.
- Historical phase docs `docs/PHASE0.md`–`docs/PHASE8.md` describe the deprecated
  emulated/hybrid era and are kept for context only.
