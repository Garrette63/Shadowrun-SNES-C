# Custom Enemy Corpse Artwork Workflow

This document records the process used to build the animated enemy corpses.
Every enemy actor type that leaves a body now uses custom lying corpse art:
the hand-authored Massive Orc art is art set 0, and the other 151 distinct
enemy sprite art sets (covering all 239 non-empty enemy sprite kinds) are
generated from the living front/back sprites. It covers the stock corpse format, palette
selection, enemy sprite extraction, animation design, safe ROM placement,
runtime hooks, and verification.

The implementation lives in:

- `tools/shadowrun_corpse_art.h` — hand-authored Massive Orc frame record,
  piece list, tile blocks, and per-animation-step tile words (art set 0).
- `tools/shadowrun_enemy_corpse_art.h` — generated tile blocks for the other
  151 enemy art sets plus the actor-kind → art-set/palette-key table.
- `tools/gen_enemy_corpse_art.py` — reproducible generator for the generated
  header (reads the ROM actor definition table and valid enemy sprite kinds).
- `tools/shadowrun_native.c` — actor→corpse mapping, spawn/frame redirects,
  in-memory ROM installer, per-object `$80:ABBC`/`$80:B1DB` wrappers, and the
  `$81:A914` virtual tile-upload wrapper.

---

## 1. How stock corpse rendering works

Kind `$0099` is the stock "death remains" sprite kind. Script `$0090` uses
frame 0 (eight facing variants: face 0 is a blood pool, faces 1–7 are the
generic lying corpse); script `$0152` uses static frame 2; actor type `$1936` /
script `$0282` uses frame 1 for the animated blood pool.

The current implementation repurposes **kind `$0099` frame 1** as the custom
animated enemy corpse frame and redirects actor type `$1936` to frame 0,
restoring its original frame-1 extents/z values. Stock frames 0 and 2 are
untouched.

For any mapped enemy actor (`s_corpse_defs[]` entry with
`corpse_frame == SR_CORPSE_CUSTOM_FRAME`):

1. Spawn/frame wrappers (`$80:A7C2` and `$80:D12C`) record the variant and
   redirect frame requests 0/2 to custom frame 1.
2. Frame 1's shared 12-word table points every step at piece-list slot
   `$9B:9BC0`.
3. The `$80:ABBC` wrapper runs for each active object and, before the engine
   processes that object's animation tick, rewrites the selected piece-list
   slot's four tile words from `$120C` (the animation word offset).
4. The engine queues/uploads the selected 64-byte tile blocks and builds OAM
   entries from the same linked-list nodes.
5. The `$81:A914` tile-upload wrapper drains the queue; generated corpse
   blocks use virtual source bank ranges and are served from
   `s_enemy_corpse_tiles` instead of ROM.

The frame's OAM attributes, palette, and cell ordering all come from the frame
record and piece-list trailer, not from the tile art itself.

---

## 2. Recipe for another enemy

### 2.1 Find the actor type and living sprite kind

The actor definition table is at `$8D:B031`, with 7-byte entries indexed by
actor type:

- offset 0: flags
- offsets 1–2: record pointer
- offsets 3–4: sprite kind (for example Massive Orc `$000A`; some variants
  use `$0061`)
- offsets 5–6: actor script

Map the enemy's actor types to a corpse variant in `s_corpse_defs[]` in
`tools/shadowrun_native.c`. All mapped variants point at custom frame 1.
Actor types not in `s_corpse_defs[]` are resolved dynamically from the actor
definition table at `$8D:B031`, so every enemy that leaves a default body is
covered. `tools/gen_enemy_corpse_art.py` scans all valid actor kinds in that
table, groups them by their living front/back piece-list words, and writes the
actor-kind → art-set/palette-key table in `shadowrun_enemy_corpse_art.h`.
Re-run the generator after changing a living sprite art set.

### 2.2 Read the enemy frame header (especially palette key byte 2)

Kind frame lists start at `$8C:ED8A + 2 * kind` (16-bit pointers to frame
pointer lists). Frame pointers are in bank `$8C`.

Each frame record starts with an 8-byte header:

| Offset | Meaning |
|---|---|
| 0 | animation speed |
| 1 | animation step count / flags |
| 2 | **palette key / sort byte** (stored into object `$1264`) |
| 3–4 | signed X extent |
| 5–6 | signed Y extent |
| 7 | signed Z offset |

The palette key is the important byte for color matching. The game does not
use a fixed palette per object; each frame the palette allocator resets
(`$81:A7FC`) and assigns distinct frame byte-2 values to free OBJ palette rows
(`$80:AA97`). `$81:A8D5` then copies 15 colors (30 bytes) from the ROM palette
table:

```
palette row base = $8D:F1CC + key * 32
```

(File offset for CPU address `$8D:F1CC` is `$6F1CC`; the first 15 words of
the row are color indices 1..15 and the row is padded to 32 bytes.)

Examples:

| Frame | Key | Palette row address | Look |
|---|---:|---|---|
| Massive Orc living enemy (`$000A`) | `$06` | `$8D:F28C` | green armor, pink/tan skin, browns, gold |
| Stock generic corpse | `$38` | `$8D:F8CC` | brown/orange body, purple accents |

**To make the corpse match the living enemy, use the enemy frame's byte 2 as
the corpse's palette key.** The dynamic allocator then loads the enemy palette
for the corpse regardless of which OBJ palette row number it is assigned that
frame. Because all custom corpses share frame 1, the native frame/select
wrappers override the object's `$1264` palette key per actor kind from
`s_corpse_kind_art[]`; the shared frame header keeps the orc key `$06` as its
default.

Important: tile data stores **palette indices**, not RGB colors. The corpse
tile indices must be in the same palette-index space as the enemy art. If the
art is derived from enemy tile strips, keep the original enemy indices and
just use the enemy's palette key. Do not remap to the generic corpse palette;
that palette has no green/pink entries.

For Massive Orc the shared custom frame header is:

```
1C 0C 06 F8 0A F8 08 00
```

- `1C 0C`: stock 12-step death-remains timing.
- `06`: default living Massive Orc palette key (overridden per object for
  other actor kinds).
- `F8 0A F8 08 00`: signed world extents X `-8..+10`, Y `-8..+8`, Z `0`.
  The cursor target scanner (`$80:BC8E`) derives the hand-cursor interaction
  box from the frame extents; all-zero extents collapse that box so the corpse
  can never be targeted or examined. These extents cover the rendered 34x14
  two-cell lying sprite without changing OAM placement, and Z `0` keeps the
  body on the floor. `sr_corpse_apply_bounds()` also reapplies them at runtime
  so existing save states created with zero extents become interactable again.

### 2.3 Extract enemy tile art

Sprite frames reference piece lists through per-facing word tables:

- facing offset bytes are at `frame + 8 .. frame + 15`;
- words for a facing start at `frame + 8 + offset`; each step reads one
  16-bit word.

A 16-bit word `W` points to a piece list:

- `bit15` set → piece list is in bank `$9C`, otherwise bank `$9B`;
- piece-list address = `(W & $7FFF) | $8000`.

Piece-list layout:

```
byte 0              : piece count (16x16 cells)
bytes 1 .. 4*count  : per cell, two 16-bit tile words:
                      word0 = top 16x8 strip, word1 = bottom 16x8 strip
trailer (at end)    : see below
```

Each 64-byte tile block is **two 32-byte 4bpp tiles side by side**, i.e. a
16x8 strip. The 32-byte 4bpp tile format is row-interleaved 16-bit words:

```python
def decode_tile(d):  # d = 32 bytes -> 8x8 palette-index grid
    g = [[0] * 8 for _ in range(8)]
    for y in range(8):
        p0, p1 = d[2*y], d[2*y+1]             # plane 0 / plane 1
        p2, p3 = d[16 + 2*y], d[16 + 2*y+1]   # plane 2 / plane 3
        for x in range(8):
            bit = 7 - x
            g[y][x] = ((p0 >> bit) & 1) | (((p1 >> bit) & 1) << 1) \
                    | (((p2 >> bit) & 1) << 2) | (((p3 >> bit) & 1) << 3)
    return g
```

Encode with the inverse. A 16x16 cell is two 16x8 blocks: top strip and bottom
strip.

Tile word encoding:

```
address = W & $FFC0                  # SNES address inside the source bank
source bank = $8E + (W & $3F)        # bank value used by the engine
file offset = ((source_bank & $7F) << 15 | (address & $7FFF)) & (romSize-1)
```

The 1 MB LoROM mirrors banks above `$9F`, so e.g. source bank `$AD` maps to
ROM bank `$8D` and `$AA` maps to ROM bank `$8A`.

### 2.4 Build the animation frames

Every corpse art set uses 32 tile blocks: 16 for the face-up variant and 16
for the face-down variant.

- Face-up: four stages of the left 16x16 half (`L0`..`L3`: clean, light
  static, medium static, heavy static) and four of the right half (`R0`..`R3`).
- Face-down: four stages of the left half (`FL0`..`FL3`) and four of the right
  half (`FR0`..`FR3`).

Each stage is two 64-byte blocks (top 8 rows and bottom 8 rows), stored
**half-major**: `L0..L3` (blocks 0-7), `R0..R3` (8-15), `FL0..FL3` (16-23),
`FR0..FR3` (24-31), so `16 cells * 2 = 32` blocks. The hand-authored Massive Orc set (art set 0)
encodes its 12-step sequence in `s_massive_orc_corpse_steps[12][4]` and
`s_massive_orc_corpse_fsteps[12][4]`; generated sets use the shared
`s_corpse_stage_pattern[12][2]` in `shadowrun_native.c`:

```
frame 0: L3 R3    frame 4: L3 R1    frame 8:  L2 R0
frame 1: L3 R2    frame 5: L1 R3    frame 9:  L1 R1
frame 2: L2 R3    frame 6: L2 R1    frame 10: L1 R0
frame 3: L2 R2    frame 7: L1 R2    frame 11: L0 R0 (clean)
```

Each step's four words are `[Ltop, Lbottom, Rtop, Rbottom]` (face-up) or
`[FLtop, FLbottom, FRtop, FRbottom]` (face-down). Generate static variants from
the clean base by row shifts, dropped pixels, bright glitch pixels, and
horizontal streaks, using only indices that exist in the enemy's palette. Keep
the silhouette readable in every step; the point is that every animation frame
shows the enemy corpse, not the generic human corpse.

**Generated art sets.** `tools/gen_enemy_corpse_art.py` groups actor kinds by
their living front/back piece-list words, then for each distinct art set:

1. extracts the living front sprite (prefer face 1) for face-up and back
   sprite (prefer face 5) for face-down, falling back to other non-empty
   facing slots for sprites that only have four or one direction;
2. crops to the sprite bounds, rotates 90° clockwise (head right, feet left),
   and scales down only when needed to fit 32×14; small sprites are never
   upscaled, so the corpse is never larger than the living enemy;
3. builds the four glitch stages per half and encodes the 32 blocks.

The Massive Orc art set (0) keeps its hand-authored face-down transform:
vertical-flip each 16×16 cell and remap bright skin indices `8 -> 3`, `9 -> 4`
to green back armor. Generated sets use the enemy's own back sprite instead.
No extra blocks are needed for west-facing poses: W swaps the two cells and
sets the `0x40` H-flip flag on whichever face variant is active.

**Directional poses.** The orc corpse has two horizontal lying directions
selected from the corpse object's facing direction `$11B4`, each available in
face-up or face-down form (four pose entries total):

| Direction `$11B4` | Compass | Direction pose | Construction |
|---|---|---|---|
| 5, 6, 7, 0 | N, NE, E, SE | E | horizontal, head right (`L` + `R` or `FL` + `FR`) |
| 1, 2, 3, 4 | S, SW, W, NW | W | horizontal mirror (swap cells + `0x40` H-flip flags) |

This mirrors the stock generic corpse grouping (faces 1–4 vs 5,6,7,0).
Vertical / near-vertical poses were tried and removed: a straight-up or
straight-down body looked wrong in the isometric view (and vertical trailer
bounds such as `08 2A` also shifted the OAM anchor and set the `$0800`
off-screen flag). Keep bodies horizontal even for south/north-facing deaths.

The four pose entries are `(direction, face)` = E-up, W-up, E-down, W-down.
Every pose uses the same trailer fragments (only the face-specific step table
and cell order change):

```
E: 22 0E 12 00 00    (bounds 22 0E, 1 row x 2 cols, flags 00 00)
W: 22 0E 12 40 40    (same grid/bounds, H-flip both cells)
```

W reuses the active face variant's 16 tile blocks; only the cell order and
per-cell H-flip flags change, so no extra tile blocks are needed.

**Random face choice per death.** At corpse spawn, each mapped Massive Orc
rolls a 50/50 face-up/face-down choice using `sr_corpse_roll_face_down()`. The
native layer mixes the object slot, victim coordinates, captured facing
direction, and current frame counter into a small xorshift/mix PRNG state
(`s_corpse_face_rng`) that advances on every roll, so successive deaths vary
while remaining reproducible for probe runs that spawn at the same state. The
result is stored in `s_corpse_face_down[slot/2]` (0 = face-up, 1 = face-down)
and cleared when the corpse slot is reused. Facing and face are independent:
facing selects E or W, and the 50/50 roll selects face-up or face-down.


### 2.5 Piece-list trailer and why it matters

The trailer begins immediately after the cell data:

| Trailer byte | Meaning |
|---|---|
| `T0` | screen width bound (`$22` for lying corpse) |
| `T1` | screen height bound (`$0E` for lying corpse) |
| `T2` | grid size: **high nibble = rows, low nibble = columns** |
| `T3 + cell` | per-cell flags: bit `$20` = skip cell, bits `$C0` = flips |

For a 2-cell horizontal corpse (`L`, `R`) use `T2 = $12` (1 row, 2 columns).
Cell traversal is **column-major** (for each column, iterate rows), so the
node/linked-list order maps `L` to the left cell and `R` to the right cell.

The per-cell flag bytes are required: the OAM builder reads one byte per cell
starting at `T3`. For two cells, use `T3 = 0, T4 = 0`. Leaving the second
byte as stale ROM data can set OAM H/V flip bits on the right half (this
happened with a truncated 13-byte list; the fix is the 14-byte list).

Typical lying-corpse trailer: `22 0E 12 00 00` (5 bytes for 2 cells). The
existing custom piece list is 14 bytes total:

```
02 [4 tile words = 8 bytes] 22 0E 12 00 00
```

The trailer bounds `22 0E` keep culling and the cursor target box identical
to the stock lying corpse; the zero cell flags keep both halves unflipped.
For directional art the trailer is pose-specific (see 2.4): the runtime
rewrites all 14 bytes of the shared slot, including bounds, grid, and cell
flags, before each object's animation tick and projection/OAM build.

### 2.6 Frame record layout

For the custom animated frame, all eight facing offsets share one 12-word
table:

```
bytes 0-7   : 1C 0C <enemy palette key> 00 00 00 00 00
bytes 8-15  : 08 08 08 08 08 08 08 08   (all facings -> offset 0x08)
bytes 16-39 : 12 copies of the piece-list pointer word
              ($1BC0 for $9B:9BC0)
bytes 40-207: zero padding
```

The frame record is 208 bytes because it replaces the kind `$0099` frame-1
slot in the frame-data bank.

### 2.7 Choose safe tile block and piece-list destinations

Do not overwrite live sprite data. The previous `$94:9D80..$9E40` patch was
actually referenced by another sprite kind; the current implementation moved
the hand-authored Massive Orc art to zero-filled padding gaps and
unreferenced tile blocks:

- Face-up 16 blocks: `$8D:EC80, ECC0, ED00, ED40, ED80, EDC0, EE00, EE40,
  EE80, EEC0, EF00, EF40` (12 blocks), `$8D:D600, D640, D680` (3), `$8A:8080`
  (1).
- Face-down 16 blocks: `$8D:D700` (1), `$8A:80C0` (1), `$95:F380, F700` (2),
  and `$91:B100, B140, B180, B1C0, B200, B240, B280, B2C0, B300, B340, B380,
  B3C0` (12 unreferenced tile blocks in bank `$91`).

Generated enemy art does **not** need new ROM destinations. Its tile words use
virtual source bank ranges allocated from free tile-word space; the generator
writes the range table into `shadowrun_enemy_corpse_art.h`. The `$81:A914`
tile-upload wrapper recognizes those ranges and serves the 64-byte blocks from
`s_enemy_corpse_tiles` before writing VRAM. `tools/gen_enemy_corpse_art.py`
verifies that no live piece list uses any allocated `(bank, block)` range.

To find safe blocks for a new hand-authored art set:

1. Enumerate all kind frame lists and parse every valid piece-list pointer.
2. Mark all referenced tile blocks `(bank, addr)`.
3. Search the ROM for aligned, all-zero 64-byte blocks that are not
   referenced; prefer padding gaps between data structures (e.g. `$8D:EC80..EF40`).
   For larger sets, unreferenced tile blocks in banks `$8E-$95` are also
   candidates; verify with the full frame enumeration and the phase9 parity
   scenarios.
4. Avoid overwriting stock frame/piece-list data. The shared dynamic piece-list
   slot `$9B:9BC0` is already reused by the previous corpse patch; for a
   second concurrent custom corpse variant, select a separate unused slot and
   a separate frame record.
5. Convert each destination to a tile word:
   - bank `$8D` block at `addr`: low6 = `$1F` → source bank `$AD`,
     word = `(addr & $FFC0) | $1F`;
   - bank `$8A` block at `addr`: low6 = `$1C` → source bank `$AA`,
     word = `(addr & $FFC0) | $1C`;
   - bank `$95` block at `addr`: low6 = `$07` → source bank `$95`,
     word = `(addr & $FFC0) | $07`;
   - bank `$91` block at `addr`: low6 = `$03` → source bank `$91`,
     word = `(addr & $FFC0) | $03`.

For the Massive Orc, the 32 tile blocks are assigned as:

```
blocks 0,1   L0 top/bottom    $8D:EC80 / $8D:ECC0
blocks 2,3   L1 top/bottom    $8D:ED00 / $8D:ED40
blocks 4,5   L2 top/bottom    $8D:ED80 / $8D:EDC0
blocks 6,7   L3 top/bottom    $8D:EE00 / $8D:EE40
blocks 8,9   R0 top/bottom    $8D:EE80 / $8D:EEC0
blocks 10,11 R1 top/bottom    $8D:EF00 / $8D:EF40
blocks 12,13 R2 top/bottom    $8D:D600 / $8D:D640
blocks 14,15 R3 top/bottom    $8D:D680 / $8A:8080

blocks 16,17 FL0 top/bottom   $8D:D700 / $8A:80C0
blocks 18,19 FL1 top/bottom   $95:F380 / $95:F700
blocks 20,21 FL2 top/bottom   $91:B100 / $91:B140
blocks 22,23 FL3 top/bottom   $91:B180 / $91:B1C0
blocks 24,25 FR0 top/bottom   $91:B200 / $91:B240
blocks 26,27 FR1 top/bottom   $91:B280 / $91:B2C0
blocks 28,29 FR2 top/bottom   $91:B300 / $91:B340
blocks 30,31 FR3 top/bottom   $91:B380 / $91:B3C0
```

The installer `sr_corpse_art_install()` writes only the in-memory ROM copy:
the 208-byte frame record, the initial 14-byte piece list, and all 32 tile
blocks from `s_massive_orc_corpse_block_offsets`. The ROM file on disk is
never modified.


### 2.8 Runtime animation, directional pose, and face selection

Two per-object wrappers select art before the engine reads the shared
piece-list slot:

1. `sr_corpse_anim_wrapper()` at `$80:ABBC`:
   - called every frame for each active object with `X = object slot`;
   - on an animation tick, `$80:ABBC` reads the next frame word from `$120C`
     and queues that step's piece-list strips.
2. `sr_corpse_project_wrapper()` at `$80:B1DB`:
   - called from the field projection/OAM loop for each active object with
     `Y = object slot`;
   - reads the piece-list trailer for bounds/grid/flags and builds OAM entries.

Both call `sr_corpse_select_art(slot)` before the original routine. It checks
the slot is a mapped enemy corpse (`s_corpse_variants`, kind `$0099`, frame 1),
looks up the actor kind's art set and living palette key in
`s_corpse_kind_art[]`, writes the palette key to `$1264 + slot`, and computes:

```c
step = clamp(((off - 0x08) >> 1), 0, 11);
dir  = $11B4 & 7;                    // 0=SE,1=S,2=SW,3=W,4=NW,5=N,6=NE,7=E
dir_pose = dir_to_pose[dir];         // {0,1,1,1,1,0,0,0} = E,W,W,W,W,E,E,E
face = s_corpse_face_down[slot/2] ? 1 : 0;
pose = face * 2 + dir_pose;          // 0=E-up,1=W-up,2=E-down,3=W-down
```

and calls `sr_corpse_set_piece_pose(art_set, pose, step)`, which rewrites all
14 bytes of the shared piece-list slot: count, four tile words from the art
set's pose/step table (swapping the two cells for W), and the 5-byte pose
trailer. Art set 0 uses the hand-authored orc step tables; generated art sets
compute virtual tile words from `s_corpse_stage_pattern` and the art set's
32-block base.

- Each pose/step points at distinct tile blocks, so queued uploads reference
  different tile data even when several corpses with different
  directions/faces/art sets animate in the same frame. Generated blocks use
  the virtual bank ranges and are served by the `$81:A914` upload wrapper.
- The face variant is chosen once at spawn (`s_corpse_face_down[slot/2]`) by a
  50/50 PRNG roll that mixes slot, victim coordinates, facing direction, and
  the SNES frame counter into `s_corpse_face_rng`; the flag and direction are
  cleared when the corpse slot is reused. Both face variants share the same
  E/W orientation and animation timing.
- The shared trailer would be a conflict for multiple static corpses if it
  were only updated during animation ticks. The second wrapper at `$80:B1DB`
  rewrites the correct trailer immediately before each object's projection and
  OAM build, so corpses facing different directions coexist correctly.
- The cache triple `s_corpse_piece_art` / `s_corpse_piece_pose` /
  `s_corpse_piece_step` avoids redundant writes; all three are reset by
  `sr_corpse_art_install()`.
- Script `$0152` does not copy the victim's facing direction onto the spawned
  remains, so the spawn wrapper captures it into `s_corpse_dirs[slot/2]`
  (direction + 1, 0 = unset), writes the object field too, and rolls the
  face-up/face-down variant into `s_corpse_face_down[slot/2]`. Coordinate
  matching prefers a same-coordinate actor slot whose object kind still equals
  the enemy sprite kind; otherwise a stale same-coordinate slot with default
  direction 0 can be selected.
- The frame wrapper overrides the object's palette key after the frame command
  runs, because the shared frame-1 header still carries the orc key `$06`;
  `sr_corpse_select_art()` also rewrites it each frame as a safety net.
- The art set, pose direction, and face variant are persisted in the corpse
  object's unused record-pointer field (`$13C4 + slot`, magic bit 15); the
  living palette key remains in the object's `$1264` field.
  After a save-state load or process restart the native variant arrays are
  empty, so `sr_corpse_select_art()` and the frame wrapper decode this metadata
  and restore the correct corpse art instead of falling back to the stock
  corpse.

To add a new enemy art set, add its actor kinds to `s_corpse_defs[]` and run
`tools/gen_enemy_corpse_art.py`; the generator groups kinds by their living
front/back piece-list words and emits the actor-kind → art-set/palette-key
table. No new frame record or piece-list slot is needed because all custom
corpses share frame 1 and the `$9B:9BC0` piece-list slot.

### 2.9 Verification checklist

For the enemy corpse implementation, the following was verified:

1. **Animation progression**: with a probe spawning kind `$0099` / script
   `$0090` against `saves/slot_03.state`, object `$120C` advances
   `08 → 0A → ... → 20`; the piece-list words advance through all 12 steps;
   final `$1054 = $8001`, `$141C = $0001` (decal flag), `$1474 = $0004`.
2. **Full-size game check**: probe screenshots show the orc corpse in every
   animation step, ending on the clean resting orc. `$80:ABBC` updates every
   step and all 12 frames are visible before the decal flag is set. Both the
   face-up and face-down graphics render cleanly in both E and W poses (the
   face-down art is the vertically rolled green-backed variant).
3. **Palette check**: after setting the custom frame's palette key to `$06`,
   the live CGRAM row selected by the corpse's OAM attribute matches
   `$8D:F28C` (the living Massive Orc palette) and 254/254 opaque pixels in
   the final frame match the key-`$06` palette colors.
4. **OAM/trailer check**: left and right cells have matching attributes,
   OAM tile bases match the piece-cell node values, and the VRAM tile blocks
   land at those bases.
5. **Direction/face check**: forcing each victim direction 0..7 and spawning
   script `$0090` selects a horizontal E/W pose and a face variant:
   - dirs 0,5,6,7 → E: horizontal cells at raw OAM x=165/181, y=62; no flips
     for face-up, H-flip for face-down;
   - dirs 1,2,3,4 → W: same cells/x/y; both OAM attrs `0x40` H-flip.
   VRAM contains the face-up block set (blocks 0-15) or the face-down block
   set (blocks 16-31), never both for the final frame (ignore all-zero filler
   blocks when searching VRAM). With the probe's fixed seed, dirs 0,1,3,4 roll
   face-up and dirs 2,5,6,7 roll face-down, exercising E-up, W-up, E-down and
   W-down; live deaths advance `s_corpse_face_rng` on every spawn so the 50/50
   roll varies. No direction produces a vertical body. All poses finish with
   `$141C = $0001` and `$1474 = $0004`.
6. **Stock paths**: script `$0152`, stock generic corpse frame 0/2, and actor
   `$1936` blood-pool fallback still work; `$1936` redirects to frame 0 with
   original extents `FFFC,0005,FFF8,0008,0004`.
7. **Corpse interaction**: with the live slot-2 save (custom orc corpse stored
   with zero extents), cursor targeting over the corpse acquires kind `$0099`
   and shows `body` / `Examine`; walking within interaction range and examining
   shows `Worn Leather Jacket` and moves the Leather Jacket item actor to the
   corpse. Existing saves with zero extents are repaired by
   `sr_corpse_tick()` / `sr_corpse_select_art()`.
8. **Full regression**: `bash tools/phase9_native.sh` passes all strict-native
   scenarios (`5800/5800`, `3000/3000`, `2400/2400`, `10000/10000`,
   `14000/14000`, fallback `0`).
9. **All enemy kinds**: a probe spawning kind `$0099` / script `$0152` for
   representative actor types across the 239 non-empty enemy sprite kinds
   (including actor types outside `s_corpse_defs[]`, resolved dynamically from
   the actor definition table) verifies frame 1, the expected living palette
   key from `s_corpse_kind_art[]`, and VRAM upload of the generated art set.
   A concurrent probe with six different enemy kinds verifies that all art
   sets upload together in the same frame.

Reusable probe checks:

- spawn with `func_table_call_jsr($80A7C2)` (`kind=$0099`, x=slot for script
  `$0090` or x=X for script `$0152`, y, z, script);
- dump object fields `$1054`, `$10AC`, `$120C`, `$141C`, `$1474`, `$3F5C`;
- dump OAM shadow at WRAM `$3CE4` and inspect tile/attr bytes;
- search VRAM ($0000..$FFFF) for the expected 64-byte tile block patterns;
  distinguish face-up (blocks 0-15) from face-down (blocks 16-31), skipping
  all-zero blocks because they match everywhere;
- dump CGRAM and compare the selected OBJ palette row to
  `$8D:F1CC + key*32`.


### 2.10 Regeneration and validation workflow

Use this end-to-end sequence whenever the generated corpse art, the actor-kind
mapping, or the shared lying transform changes.

#### A. Regenerate the header

```bash
python3 tools/gen_enemy_corpse_art.py
```

The generator reads `Shadowrun (USA).sfc`, scans the actor definition table at
`$8D:B031`, collects non-empty enemy sprite kinds, groups them by their living
front/back piece-list words, and writes
`tools/shadowrun_enemy_corpse_art.h`. With the current ROM it prints:

```
wrote .../tools/shadowrun_enemy_corpse_art.h (309248 tile bytes, 239 actor kinds, 151 generated art sets, 7 virtual ranges)
```

The output is deterministic: glitch seeds are derived from the actor kind,
facing, and stage, so re-running the generator must produce a byte-identical
header (`git diff --exit-code tools/shadowrun_enemy_corpse_art.h`). Never
hand-edit the generated header; change the generator instead. If the counts
change unexpectedly, inspect which actor kinds or art-set signatures changed
before committing.

The generator performs these steps for every distinct art set:

1. Chooses the living front/back sprites: face 1 / face 5 when they are
   non-empty, otherwise any available facing slot (this covers the four- and
   one-direction enemy sprites that previously fell back to the default
   corpse).
2. Crops to opaque bounds, rotates 90° clockwise, and fits the result into the
   32×14 lying area without upscaling.
3. Builds four glitch stages per face variant (clean, light, medium, heavy
   static) using palette indices that exist in the enemy palette.
4. Encodes each stage as four blocks in **half-major order**: `L0..L3`,
   `R0..R3`, `FL0..FL3`, `FR0..FR3`.
5. Allocates virtual source-bank ranges from `(low6, block)` pairs that no live
   piece list references.
6. Emits the tile bytes, virtual range tables, and actor-kind → art-set /
   palette-key table.

#### B. Layout self-check

`build_art_set()` now decodes every block it just encoded back through the
exact runtime layout used by `sr_corpse_set_piece_pose()` and asserts that all
four stages of both face variants equal the intended grids. A stage-major
ordering error, swapped top/bottom block, or tile-encoding bug therefore fails
generation with:

```
AssertionError: layout round-trip failed for kind $XXXX face index N stage M
```

Do not remove this assertion or bypass it. For an external spot check, decode
an art set's blocks from the header using this runtime layout:

```
face-up:   Lstage = base + stage*2,      Rstage = base + 8 + stage*2
face-down: FLstage = base + 16 + stage*2, FRstage = base + 24 + stage*2
base = (art_set - 1) * 32
```

Each stage is `[top_block, bottom_block]`. Reconstructing clean stage 0
(`L0` blocks 0/1 + `R0` blocks 8/9, or face-down `FL0` blocks 16/17 + `FR0`
blocks 24/25) must equal the clean lying base, and stage 3 must equal the
heavy-glitch grid. The mage (`$006B`) regression was caught this way: the
runtime layout was correct, but the generator had written `L0,R0,L1,R1...`
(stage-major) instead of `L0..L3,R0..R3`, producing garbled art and two lower
halves stacked together.

#### C. Rebuild and run the regression

```bash
bash tools/phase9_native.sh
```

This rebuilds `build/srrun_native` and runs the strict-native parity scenarios.
Expected result:

```
boot_to_gameplay: 5800/5800 matches, fallback=0
boot_to_newgame: 3000/3000 matches, fallback=0
title_cursor_down: 2400/2400 matches, fallback=0
gameplay_extended: 10000/10000 matches, fallback=0
gameplay_fuzz2: 14000/14000 matches, fallback=0
Strict native multi-scenario parity passed.
```

Also run `git diff --check` before finishing to catch whitespace problems in
the touched docs/headers.

#### D. Focused runtime probes

Run focused spawn probes per kind. A passing line reports the custom corpse
kind/frame, expected palette key, nonzero generated art set, and VRAM upload:

```
PASS kind=006B type=0188 actor=00 obj=52 okind=0099 frame=0001 key=0022 expkey=22 art=90 off=000A vram=1
```

Useful checks after a generator change:

- mage `$006B` (actor type `$0188`) and robed enemy `$0059` (type `$098B`);
- previously-skipped kinds such as `$0001`, `$0023`, `$0065`, `$004B`,
  `$00B2`, `$00E8`;
- a large/orc kind and a small single-direction sprite;
- save/load: spawn a corpse, save/load or restart the native process, and
  verify the art set/pose/face metadata is restored from `$13C4 + slot` and
  not reset to the stock corpse.

When using a multi-kind probe loop, note that spawning many actors in one
process can eventually trip an unrelated missing native routine (`$807C7C`)
for a later kind. Run `ONLY_KIND=0x...` individually to isolate corpse checks
instead of treating that crash as a corpse-art failure. Probes restore their
save slot; confirm no save file was unintentionally left modified.

#### E. In-game visual sign-off

Relaunch `build/srrun_native` (or `tools/play_native.sh`) and test **new
kills**, because pre-existing default corpses in old saves are not converted.
Confirm:

- non-orc enemies show their own full body, not the generic human corpse;
- the mage and robed enemies show one complete body, not stacked or scrambled
  halves;
- small enemies are not enlarged/stretched, and no corpse exceeds the living
  sprite bounds;
- face-up, face-down, east-facing, and west-facing poses all look correct;
- killing several enemies in the same area keeps each corpse's own art and
  palette;
- loading a save state preserves the corpse art of previously killed enemies.

#### F. Troubleshooting generated corpse art

| Symptom | Likely cause | Fix / check |
|---|---|---|
| Garbled body, mixed top/bottom, or two halves stacked | Generated blocks written in stage-major order instead of half-major | Keep generator loops half-then-stage; run the `build_art_set()` round-trip assertion and inspect decoded stage 0 |
| Missing lower half, split sprite, odd color artifacts | A 16×16 cell encoded as only the top 8-row block | Encode both blocks per stage cell; assert `len(blocks) == 32` and each block is 64 bytes |
| Corpse larger than the living enemy or mage stretched | Upscaling the rotated sprite into the 32×16 cell | Use `target_w = min(32, rw)`, `target_h = min(14, rh)` and center; never upscale |
| Enemy still shows the stock generic corpse | Actor kind missing from `s_corpse_kind_art[]`, or kind has only non-1/non-5 faces | Confirm actor type/kind from `$8D:B031`; check generator's face fallback and mapping table |
| Corpse has wrong colors | Palette key differs from the living frame header byte 2, or art uses indices outside the palette | Compare `expkey` in probe output with `s_corpse_kind_art[]`; keep living palette indices and override `$1264` |
| Corpse reverts to stock after reload/restart | Metadata not persisted or decoded from the object slot | Check `$13C4 + slot` magic/art/pose/face fields in save/load probe; old saves created before metadata persistence are not retroactive |
| Corpse missing or wrong direction after a kill | Spawn wrapper matched a stale same-coordinate actor slot | Prefer the actor whose object kind still equals the victim kind; capture `$11B4` at spawn (pitfall 14) |
| VRAM probe reports `vram=0` | Virtual range mapping or tile-upload wrapper mismatch | Compare `s_enemy_corpse_virtual_*` ranges with `sr_corpse_virtual_word()` and the `$81:A914` wrapper; confirm block index is inside a range and `data_index < art_sets * 32` |


---

## 3. Pitfalls that cost time in the Massive Orc work

1. **SNES 4bpp tiles are row-interleaved words**, not sequential bitplanes.
   Decoding as `plane0[8], plane1[8], plane2[8], plane3[8]` produces garbage
   colors and shapes.
2. **A 64-byte block is 16x8 (two tiles side by side)**, not 8x16. A 16x16
   cell is top strip + bottom strip.
3. **The piece-list trailer's grid nibble is rows in the high nibble,
   columns in the low nibble**, and cell traversal is column-major.
4. **The OAM loop reads one flag byte per cell after the trailer**. Do not
   truncate the piece list; include a zero byte for every cell (the 2-cell
   orc needs `22 0E 12 00 00`).
5. **Colors are dynamic palette indices, not fixed RGB**. Match the enemy by
   setting the frame header byte 2 to the enemy's palette key; do not assume
   the corpse uses palette row 1 or the generic corpse palette. Because all
   custom corpses share frame 1, the native frame/select wrappers override the
   object's `$1264` palette key per actor kind.
6. **Tile words can point at mirrored ROM banks.** Banks `$A0..` wrap in
   1 MB LoROM; verify the file offset formula rather than assuming bank
   `$8D` can only be addressed as `$8D`.
7. **The old `$94:9D80..$9E40` blocks were live data for another sprite.**
   Always enumerate `$9B/$9C` piece lists and mark source tile blocks before
   choosing destinations.
8. **Keep lying-corpse bounds in the trailer** (`22 0E`). A tall
   standing-sprite trailer makes the cull test treat the corpse as off-screen,
   skips the decal flag, and enlarges the cursor target box. Trailer bounds
   also position the OAM origin; do not use vertical poses/trailers (`08 2A`
   shifted the body and set `$1474` bit `$0800`, skipping the `$141C` decal
   flag). Map north/south facing to the horizontal E/W poses instead.
9. **Keep nonzero frame-header extents for interactive corpses.** The target
   scanner (`$80:BC8E`) computes the cursor/Examine hit box from the frame
   header extents; all-zero extents made custom corpses completely
   untargetable. Use extents matching the lying sprite (`F8 0A F8 08 00` for
   the 34x14 two-cell corpse) and keep Z byte 7 at `0` so the body stays on
   the floor. OAM positioning comes from the piece-list trailer bounds, not
   these extents.
10. **`$1936` / script `$0282` is the only other frame-1 user.** Redirect it
    to frame 0 and restore its original frame-1 extents/z values whenever
    repurposing frame 1.
11. **Do not rely on `$80:AD9F` being entered through the function table for
    per-frame animation ticks.** `$80:ABBC` is the per-object animation update
    path that queues strips and is the reliable hook for per-step art.
12. **Directional poses need pose-specific trailers, and a single shared
    piece-list slot is read again during projection/OAM build.** Updating the
    trailer only on animation ticks is not enough when multiple final corpses
    face different directions. Wrap the per-object projection/OAM routine
    `$80:B1DB` (Y = object slot) and rewrite the 14-byte slot there as well.
13. **Test with a probe that inspects WRAM/VRAM/OAM/CGRAM**, not just
    screenshots: palette slot assignment, OAM flip bits, and cell tile bases
    are easier to catch in raw tables than by eye.
14. **Script `$0152` leaves the spawned corpse direction at 0**, and saves can
    contain stale actor slots at the same coordinates with direction 0. Capture
    the victim direction at spawn time (preferring the slot whose object kind
    matches the enemy kind) instead of relying on the corpse's `$11B4` field.
15. **Encode both halves of a 16x16 cell.** A cell is four 8x8 tiles = two
    64-byte blocks: rows 0-7 (top) and rows 8-15 (bottom). Encoding only the
    first 8 rows leaves the trailing bottom blocks empty and produces split,
    stacked, or yellow-artifact sprites even though the first blocks look
    valid; assert the tile array is exactly `block_count * 64` bytes.
16. **The hand-authored orc face-down art flips all 16 rows of each cell, then
    remaps the skin indices.** Flipping only 8 rows or relying on OAM V-flip
    changes nothing useful: OAM V-flip is already the horizontal-axis flip for
    W cells and does not replace the full vertical roll used for the orc
    face-down variant. Apply the vertical flip plus `8 -> 3`, `9 -> 4` remap to
    every orc stage. Generated art sets instead use the enemy's own back sprite
    (face 5), so no skin remap is needed.
17. **Generated tile blocks do not need ROM destinations.** Use virtual source
    bank ranges allocated from free tile-word space; the `$81:A914` tile-upload
    wrapper substitutes `s_enemy_corpse_tiles` before writing VRAM. Verify the
    virtual ranges do not collide with any live piece-list tile word (the
    generator does this).
18. **Native variant arrays are not part of the SNES save state.** Persist the
    art set/palette/direction/face metadata in the corpse object slot (the
    unused `$13C4 + slot` record-pointer field) so loading a save or restarting
    the process does not drop existing corpses back to the stock art.
19. **Generated block order must match the runtime layout.** Blocks are
    half-major: `L0..L3` (blocks 0-7), `R0..R3` (8-15), `FL0..FL3` (16-23),
    `FR0..FR3` (24-31). Writing stage-major (`L0,R0,L1,R1...`) makes the
    runtime combine mismatched halves/stages and produces garbled corpses or
    stacked body halves. `build_art_set()` now round-trips every encoded set
    through this layout and asserts equality before writing the header.

