# Sprite projection scroll-phase smoothing (OAM-only)

## Symptom

Moving actors can alternate by 1 pixel vertically while the screen scrolls,
even when their position relative to the floor should look steady. First seen
on Kitsune walking DOWN+RIGHT in save slot 6:

```
OAM Y before fix: 96, 95, 96, 95, 96, 95, 95, 94, 95, 94
```

Also reproduced as standing/attack animation jitter when the player moves UP
in save slot 7; the underlying quarter-pixel/camera quantization affects any
animated or moving actor.

## Cause

Actor screen projection (`$80:B1DB`) uses quarter-pixel world coordinates and
quantizes the actor world term and camera scroll separately:

```
floor(actor_world / 4) - floor(camera_scroll / 4)
```

When an actor advances in half-pixel steps while the camera scroll steps in
whole pixels, the two floors carry on different frames and the OAM position can
toggle by 1px. Static actors track the background, while moving/animated actors
can beat against it.

## Failed approach (do not use)

An earlier fix temporarily adjusted actor world fields (`$0E44`/`$0F4C`) around
`$80:B1DB`. That changed B1DB branch paths and CPU cycle counts (small cycle
drift per actor), which eventually diverged game logic/NPC movement in slot 7 —
even though the actor fields were restored. It also required handling the CPU
`Y` register carefully because B1DB changes it. **Do not patch actor fields
around B1DB.**

That older scoped Kitsune-only version is recorded in `docs/` history/revert
notes if ever needed, but it is not the active implementation.

## Current fix (OAM-only)

The active implementation leaves all actor fields and `$80:B1DB` inputs
untouched, so B1DB cycles and game logic remain identical. It smooths only the
OAM bytes at write time:

- `tools/shadowrun_native.c`:
  - `sr_proj_begin()` computes a per-slot hysteresis-quantized screen pixel
    from the stock actor fields + camera scroll + `$3F5C` trailer offsets and
    stores only the resulting OAM correction `s_proj_dx` / `s_proj_dy`.
    The hysteresis steps at most 1px toward the current floor when the 0.75px
    deadband is exceeded (snapping only on larger jumps). When an actor's world
    term is unchanged between frames, it bypasses hysteresis and uses the exact
    floor, so idle/attacking NPCs track background scroll exactly in every
    direction; only moving/oscillating sprites are damped.
  - `sr_corpse_project_wrapper()` calls `sr_proj_begin()` before
    `gen_80B1DB()` and clears `s_proj_active` after it.
  - `sr_wide_oam_store_x_common()` applies `s_proj_dx` to the OAM X value after
    all engine calculations are done.
  - `sr_wide_oam_store_y()` is the matching B726 OAM Y writer, preserving the
    original bus tick and byte store semantics while applying `s_proj_dy`.
- `tools/patch_wide_emitters.py`:
  - Adds the `sr_wide_oam_store_y` prototype.
  - Patches the generated B726 `/* B770 STA */` Y store to call
    `sr_wide_oam_store_y(_e, (uint16_t)g_cpu.C)`.

The smoothing is enabled for live play by default and disabled in
headless/scripted parity runs. Override with:

- `SMK_SPRITE_ROUND=1` — force on, including headless diagnostics.
- `SMK_SPRITE_ROUND=0` — force off without rebuilding.

## Verification

- `tools/phase9_native.sh` passes all five parity scenarios with `fallback=0`.
- Slot 6 DOWN+RIGHT with `SMK_SPRITE_ROUND=1`:
  - Kitsune OAM Y becomes stable (`96, 96, 96, 96, 96, 96, 95, 95, 95, 95`).
  - The other moving actor stays steady while the stock build toggles 1px.
  - Snapshot comparisons differ **only** in the OAM staging bytes (`$3CE4..`),
    with identical CPU cycle counts and game-logic WRAM.
- Slot 7 UP with `SMK_SPRITE_ROUND=1`:
  - Kitsune standing/walk OAM Y stays stable (stock alternates).
  - Stationary NPC OAM coordinates match stock exactly (no extra 1px jump on
    camera scroll), while moving sprites are damped.
  - NPC/game state stays identical to stock; only OAM staging differs.

## Reverting / recording

### Disable without rebuilding

```sh
SMK_SPRITE_ROUND=0 ./build/srrun_native ...
```

### Revert to stock behaviour

In `tools/shadowrun_native.c`:

1. Remove `s_proj_dx`, `s_proj_dy`, `s_proj_active`, `sr_proj_round_enabled()`,
   `sr_proj_floor_div4()`, `sr_proj_begin()`, and the `sr_wide_oam_store_y()`
   helper.
2. Restore:

```c
static void sr_corpse_project_wrapper(void) {
    sr_corpse_select_art(g_cpu.Y);
    if (gen_80B1DB) gen_80B1DB();
}
```

3. Restore `sr_wide_oam_store_x_common()` to use `native_x` without
   `s_proj_active` adjustment, and remove `sr_wide_oam_store_y()`.

In `tools/patch_wide_emitters.py`:

1. Remove the `extern void sr_wide_oam_store_y(...)` prototype.
2. Remove the `/* B770 STA */` `sub_line` patch.

Then rerun `tools/phase9_native.sh` to regenerate the generated C and verify
parity.


