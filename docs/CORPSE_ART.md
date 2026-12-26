# Custom Enemy Corpse Artwork Workflow

This document records the process used to build the animated Massive Orc
corpse and explains how to repeat it for other enemies. It covers the stock
corpse format, palette selection, enemy sprite extraction, animation design,
safe ROM placement, runtime hooks, and verification.

The implementation lives in:

- `tools/shadowrun_corpse_art.h` — generated frame record, piece list, tile
  blocks, and per-animation-step tile words.
- `tools/shadowrun_native.c` — actor→corpse mapping, spawn/frame redirects,
  in-memory ROM installer, and the `$80:ABBC` per-object animation wrapper.

---

## 1. How stock corpse rendering works

Kind `$0099` is the stock "death remains" sprite kind. Script `$0090` uses
frame 0 (eight facing variants: face 0 is a blood pool, faces 1–7 are the
generic lying corpse); script `$0152` uses static frame 2; actor type `$1936` /
script `$0282` uses frame 1 for the animated blood pool.

The current implementation repurposes **kind `$0099` frame 1** as the custom
Massive Orc corpse and redirects actor type `$1936` to frame 0, restoring its
original frame-1 extents/z values. Stock frames 0 and 2 are untouched.

For a Massive Orc actor (`s_corpse_defs[]` entry with
`corpse_frame == SR_CORPSE_MASSIVE_ORC_FRAME`):

1. Spawn/frame wrappers (`$80:A7C2` and `$80:D12C`) record the variant and
   redirect frame requests 0/2 to custom frame 1.
2. Frame 1's shared 12-word table points every step at piece-list slot
   `$9B:9BC0`.
3. The `$80:ABBC` wrapper runs for each active object and, before the engine
   processes that object's animation tick, rewrites the selected piece-list
   slot's four tile words from `$120C` (the animation word offset).
4. The engine queues/uploads the selected 64-byte tile blocks and builds OAM
   entries from the same linked-list nodes.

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
`tools/shadowrun_native.c`. All variants currently point at custom frame 1 or
one of the stock generic frames.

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

**To make the corpse match the living enemy, set the custom frame header's
byte 2 to the enemy frame's byte 2.** The dynamic allocator then loads the
enemy palette for the corpse regardless of which OBJ palette row number it is
assigned that frame.

Important: tile data stores **palette indices**, not RGB colors. The corpse
tile indices must be in the same palette-index space as the enemy art. If the
art is derived from enemy tile strips, keep the original enemy indices and
just use the enemy's palette key. Do not remap to the generic corpse palette;
that palette has no green/pink entries.

For Massive Orc the fixed custom frame header is:

```
1C 0C 06 00 00 00 00 00
```

- `1C 0C`: stock 12-step death-remains timing.
- `06`: living Massive Orc palette key.
- `00 00 00 00 00`: zero X/Y extents and zero Z offset (lying on the floor;
  also prevents a giant cursor target box).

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

The Massive Orc implementation uses 32 tile blocks: 16 for the face-up
variant and 16 for the face-down variant.

- Face-up: four stages of the left 16x16 half (`L0`..`L3`: clean, light
  static, medium static, heavy static) and four of the right half (`R0`..`R3`).
- Face-down: four stages of the left half (`FL0`..`FL3`) and four of the right
  half (`FR0`..`FR3`).

Each stage is two 64-byte blocks (top 8 rows and bottom 8 rows), so
`16 cells * 2 = 32` blocks. The face-up 12-step sequence is encoded in
`s_massive_orc_corpse_steps[12][4]`, and the face-down sequence in
`s_massive_orc_corpse_fsteps[12][4]`:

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

**Face-down variant.** The face-down art starts from the face-up cell grid and
applies two deterministic changes to every stage:

1. **Vertical flip** each 16x16 cell (`rows[::-1]`). This corresponds to
   rolling a body lying on its back over onto its stomach: the long axis
   (head-right for E) stays unchanged, while the top/bottom limbs swap.
2. **Convert the bright face/chest skin to green back armor**: remap palette
   index `8 -> 3` and `9 -> 4`. Keep tan index `7` (hands/limbs), pink indices
   `5/6`, brown indices `B..E`, and existing green armor `1..4`; the result
   reads as the orc's armored back rather than a skin-facing chest.

Applying this transform to `L0..L3` and `R0..R3` produces `FL0..FL3` and
`FR0..FR3`; encode their top/bottom blocks into the second set of 16 tile
blocks. No extra blocks are needed for west-facing poses: W swaps the two
cells and sets the `0x40` H-flip flag on whichever face variant is active.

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
the art to zero-filled padding gaps and unreferenced tile blocks:

- Face-up 16 blocks: `$8D:EC80, ECC0, ED00, ED40, ED80, EDC0, EE00, EE40,
  EE80, EEC0, EF00, EF40` (12 blocks), `$8D:D600, D640, D680` (3), `$8A:8080`
  (1).
- Face-down 16 blocks: `$8D:D700` (1), `$8A:80C0` (1), `$95:F380, F700` (2),
  and `$91:B100, B140, B180, B1C0, B200, B240, B280, B2C0, B300, B340, B380,
  B3C0` (12 unreferenced tile blocks in bank `$91`).

To find safe blocks for a new enemy:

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
the slot is a mapped Massive Orc corpse (`s_corpse_variants`, kind `$0099`,
frame 1), computes:

```c
step = clamp(((off - 0x08) >> 1), 0, 11);
dir  = $11B4 & 7;                    // 0=SE,1=S,2=SW,3=W,4=NW,5=N,6=NE,7=E
dir_pose = dir_to_pose[dir];         // {0,1,1,1,1,0,0,0} = E,W,W,W,W,E,E,E
face = s_corpse_face_down[slot/2] ? 1 : 0;
pose = face * 2 + dir_pose;          // 0=E-up,1=W-up,2=E-down,3=W-down
```

and calls `sr_corpse_set_piece_pose(pose, step)`, which rewrites all 14 bytes
of the shared piece-list slot: count, four tile words from the pose's step
table (swapping the two cells for W), and the 5-byte pose trailer.

- Each pose/step points at distinct static tile blocks, so queued uploads
  reference different tile data even when several corpses with different
  directions/faces animate in the same frame.
- The face variant is chosen once at spawn (`s_corpse_face_down[slot/2]`) by a
  50/50 PRNG roll that mixes slot, victim coordinates, facing direction, and
  the SNES frame counter into `s_corpse_face_rng`; the flag and direction are
  cleared when the corpse slot is reused. Both face variants share the same
  E/W orientation and animation timing.
- The shared trailer would be a conflict for multiple static corpses if it
  were only updated during animation ticks. The second wrapper at `$80:B1DB`
  rewrites the correct trailer immediately before each object's projection and
  OAM build, so corpses facing different directions coexist correctly.
- The cache pair `s_corpse_piece_pose` / `s_corpse_piece_step` avoids
  redundant writes; both are reset by `sr_corpse_art_install()`.
- Script `$0152` does not copy the victim's facing direction onto the spawned
  remains, so the spawn wrapper captures it into `s_corpse_dirs[slot/2]`
  (direction + 1, 0 = unset), writes the object field too, and rolls the
  face-up/face-down variant into `s_corpse_face_down[slot/2]`. Coordinate
  matching prefers a same-coordinate actor slot whose object kind still equals
  the enemy sprite kind; otherwise a stale same-coordinate slot with default
  direction 0 can be selected.

If adding a second custom enemy variant, generalize this table rather than
hardcoding the Massive Orc data: add per-variant fields for the frame index,
piece-list offset, step count/table, and block destinations, then make the
frame wrapper redirect to each variant's frame and the animation wrapper write
to that variant's piece-list slot. The current frame-1 slot and `$9B:9BC0`
slot hold the Massive Orc art; a second simultaneous variant needs its own
frame record and piece-list slot.

### 2.8.1 Blood-recolored death sparkle (only with the custom corpse)

A real Massive Orc death (triggered through `$80:8691`) produces three spawns
on `saves/slot_03.state`:

1. damage number kind `$00A1` / script `$010F`;
2. the corpse kind `$0099` / script `$0090`;
3. about 15 frames later, a sparkle effect kind `$009E` frame 0 at the
   victim's position (about 1 x / 4 y units away). Script `$015E` was observed
   for orc type `$08F8`; sibling death-sparkle scripts such as `$015F` / `$0164`
   use the same kind `$009E` art, so matching is by kind and coordinates, not a
   single script id.

The `$009E` frame header uses palette key `$02` and its one-frame sparkle art
uses palette indices `7, 8, 11, 13, 15`. To make only the Massive Orc death
sparkle read as blood:

- **Associate the sparkle with the recent custom corpse.** When the spawn
  wrapper recognizes a mapped ORC corpse variant, it records the victim's
  world coordinates in a small pending ring (`s_corpse_blood_pending`, 4
  entries, 90-frame lifetime). When any kind `$009E` sparkle spawn happens
  within 32 units in x/y/z of a pending ORC corpse coordinate, the
  new object slot is added to `s_corpse_blood_effects` and the pending entry
  is consumed. Other enemy deaths have no ORC pending entry, so their
  sparkles are unchanged; object slots are cleared from the ring when reused
  or when their kind no longer equals `$009E`.
- **Use an existing stock red palette, not `$45` or CGRAM writes.** Key `$45`
  is the Nuyen/UI palette and is shared by the Nuyen display's palette row.
  Reusing key `$45`, patching its ROM row (`$8D:FA6C`), or overriding the OBJ
  CGRAM row allocated to it can turn Nuyen red. Instead the blood sparkle uses
  the existing stock palette key **`$26`**, whose indices `1..5` are already a
  red ramp (`(31,4,3)`, `(26,3,3)`, `(20,2,2)`, `(14,1,1)`, `(8,0,0)`). No
  palette bytes or CGRAM entries are modified anywhere.
- **Give marked effects a private remapped tile copy.** The stock `$009E`
  sparkle art uses palette indices `7, 8, 11, 13, 15` under key `$02`. A
  64-byte remapped top tile block (same shape, indices mapped `7->4`, `8->3`,
  `11->1`, `13->5`, `15->2`) is placed in an unreferenced bank-`$95` tile slot
  at file `$AEF40` (`$95:EF40`); the installer patches only that tile block in
  the in-memory ROM copy. The stock `$009E` piece list at `$9C:85B1` (file
  `$E05B1`) is `01 44 8D 00 80 ...`: count 1, top word `$8D44`, bottom word
  `$8000`. Its four tile-word bytes at file `$E05B2` are swapped per object
  (`47 EF 00 80` for marked objects, `44 8D 00 80` for others); the bottom
  word stays the stock empty `$8000` block. The frame/piece-list count and
  trailer are left intact.
- **Apply the swap per object before the engine reads the piece list.**
  `sr_corpse_effect_art_select(slot)` runs in the `$80:ABBC` animation wrapper,
  the `$80:B1DB` projection wrapper, and after the `$80:D12C` frame-set
  wrapper for kind `$009E`. For marked slots it swaps the shared piece-list
  words to `47 EF 00 80` and sets object `$1264+slot = $26`; for unmarked
  `$009E` slots it restores `44 8D 00 80` and key `$02`. Non-`$009E` wrappers
  also restore the stock words whenever the shared list was left in blood
  form. Marked objects therefore render the remapped red tile art through the
  stock key-`$26` palette, while all other sparkles keep stock art/key `$02`.

The pending ring is consumed when a later sparkle matches; if a death path
spawns the sparkle just before the corpse, a 30-frame recent-sparkle ring lets
the arriving ORC corpse match and tag it retroactively.

This keeps the shape/animation of the stock death sparkle while changing only
the matched Massive Orc effect to blood colors. Other `$009E` spawns remain on
key `$02` and their original palette.

### 2.9 Verification checklist

For the Massive Orc implementation, the following was verified:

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
6. **Blood sparkle check**: a lethal `$80:8691` hit on the saved Massive Orc
   (`saves/slot_03.state`) spawns `$00A1` damage number, `$0099` corpse, then
   `$009E`/`$015E` sparkle at the victim's coordinates. The sparkle object's
   `$1264` palette key becomes `$0026`; while it is projected the shared
   piece-list tile-word bytes are temporarily `47 EF 00 80` (stock
   `44 8D 00 80` otherwise), its CGRAM row is the stock key-`$26` red palette,
   and a probe screenshot shows the sparkle as a red blood burst. No palette
   bytes or CGRAM entries are written by the mod (the Nuyen/UI key-`$45` row
   `$8D:FA6C` stays stock). A standalone `$009E`/`$015E` spawn with no pending
   ORC corpse keeps `$1264 = $0002` and the stock `44 8D 00 80` words/key-`$02`
   palette.
7. **Stock paths**: script `$0152`, stock generic corpse frame 0/2, and actor
   `$1936` blood-pool fallback still work; `$1936` redirects to frame 0 with
   original extents `FFFC,0005,FFF8,0008,0004`.
8. **Full regression**: `bash tools/phase9_native.sh` passes all strict-native
   scenarios (`5800/5800`, `3000/3000`, `2400/2400`, `10000/10000`,
   `14000/14000`, fallback `0`).

Reusable probe checks:

- spawn with `func_table_call_jsr($80A7C2)` (`kind=$0099`, x=slot for script
  `$0090` or x=X for script `$0152`, y, z, script);
- dump object fields `$1054`, `$10AC`, `$120C`, `$141C`, `$1474`, `$3F5C`;
- dump OAM shadow at WRAM `$3CE4` and inspect tile/attr bytes (OBJ palette
  row is `(attr >> 1) & 7` in this engine's OAM attribute encoding);
- trigger real deaths with the shared damage routine `$80:8691` (X = victim
  slot, 16-bit A = damage, Y = `$FFFF`, DP scratch at 0) and log `$80:A7C2`
  spawn calls to see the damage number, corpse, and `$009E` sparkle order;
- search VRAM ($0000..$FFFF) for the expected 64-byte tile block patterns;
  distinguish face-up (blocks 0-15) from face-down (blocks 16-31), skipping
  all-zero blocks because they match everywhere;
- dump CGRAM and compare the selected OBJ palette row to
  `$8D:F1CC + key*32`.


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
   the corpse uses palette row 1 or the generic corpse palette.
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
9. **Zero extents/z in the frame header** prevent the corpse from floating
   above the floor; the stock corpse frame used zero extents/z after the fix.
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
16. **Face-down art must flip all 16 rows of each cell, then remap the skin
    indices.** Flipping only 8 rows or relying on OAM V-flip changes nothing
    useful: OAM V-flip is already the horizontal-axis flip for W cells and does
    not replace the full vertical roll used for the face-down variant. Apply
    the vertical flip plus `8 -> 3`, `9 -> 4` remap to every stage so the
    face-down animation matches the face-up glitch cycle.
17. **Do not use key `$45` for the death sparkle recolor.** Key `$45` is the
    Nuyen/UI palette; reusing it (or patching its ROM row `$8D:FA6C` / its
    allocated OBJ CGRAM row) makes Nuyen share the blood palette and turn red.
    Use an existing stock palette with the needed colors instead: key `$26`
    already has a 5-step red ramp at indices `1..5`, so remap the sparkle tile
    indices (`7->4`, `8->3`, `11->1`, `13->5`, `15->2`) and leave every palette
    byte and CGRAM entry untouched.
18. **When swapping a shared piece list per object, start at the tile-word
    bytes, not the piece-list base.** The `$009E` list at file `$E05B1` begins
    with count byte `01`; the words start at `$E05B2`. Writing at `$E05B1`
    corrupts the count (observed as `0x47`) and makes the effect disappear.
    The remapped tile block must also be an unreferenced block (here bank `$95`
    file `$AEF40`) and the swap applied before `$80:ABBC`/`$80:B1DB` read the
    list, restoring stock words for all other objects.
19. **The engine's OAM attribute palette row is `(attr >> 1) & 7`, not
    `attr & 7`.** Verify CGRAM rows using that formula; e.g. the corpse
    key-`$06` row appears at attr `0x24` (row 2) and the marked sparkle's
    stock key-`$26` row appears at attr `0x22` (row 1).

