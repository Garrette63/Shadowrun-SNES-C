# Native Port Balance Tuning

This file records deliberate gameplay balance changes made by the native port,
where their tuning knobs live, and how to verify changes later. The stock SNES
rules remain the baseline unless a change is listed here.

## Firearms skill damage bonus

- **Status:** active in the working tree after `v1.0.34` (not yet in a release
  at the time of writing).
- **Effect:** each raw Firearms skill level adds 5% of the equipped firearm's
  base damage, additive per level.
- **Accuracy is unchanged:** the stock hit formula still uses
  `max(FirearmsSkill - 2, 0)` (see `docs/WEAPONS_ARMOR.md`). This bonus is
  separate and starts applying at skill 1.
- **Where:** `tools/shadowrun_native.c`, `sr_firearms_damage_wrapper()`,
  registered over `$80:8A43`. The wrapper runs before `$80:8904` (the shared
  attack resolver), after `$80:8860` has populated the firing character's
  attack stats.
- **Inputs:** raw Firearms skill byte at `$7E:3C01` (loaded into DP `$AB` by
  `$80:8860`), weapon base damage in DP `$A5`. `$80:8A43` is then called
  normally so the stock accuracy clamp still runs.

### Exact formula

```text
base_damage   = weapon damage byte (equipment row offset 6)
skill         = raw Firearms skill level (0..255 byte, normally 1..15)
scaled        = base_damage * (100 + 5 * skill)
boosted       = (scaled + 50) / 100       // integer round-half-up
```

This is equivalently `round(base_damage * (1 + 0.05 * skill))`.

- Additive: skill 10 is +50% of base damage, not `1.05^10`.
- Rounded to the nearest whole point (half rounds up).
- Applied to DP `$A5` before the game rolls `1..damage` and subtracts armor in
  `$80:8691`; it does not edit the target's armor or the accuracy roll.
- Skill 0 gives no bonus. Because the result is rounded, low-damage weapons may
  not gain a visible point at every level (for example damage 3 stays 3 through
  skill 3, becomes 4 at skill 4, and 5 at skill 10).

### Worked examples

| Base damage | Skill 1 | Skill 3 | Skill 5 | Skill 10 | Skill 13 | Skill 15 |
|---:|---:|---:|---:|---:|---:|---:|
| 3 | 3 | 3 | 4 | 5 | 5 | 5 |
| 4 | 4 | 5 | 5 | 6 | 7 | 7 |
| 6 | 6 | 7 | 8 | 9 | 10 | 11 |
| 8 | 8 | 9 | 10 | 12 | 13 | 14 |
| 10 | 11 | 12 | 13 | 15 | 17 | 18 |
| 20 | 21 | 23 | 25 | 30 | 33 | 35 |

### Scope

- Applies only to the ranged weapon classes handled by `$80:8904`:
  `0` heavy/single-shot, `1` automatic, `2`/`3` (unused stock classes that fall
  into the same branch), and `6` light/pistol.
- Does **not** apply to melee classes `4`/`5`.
- Governs `$80:8A51`, `$80:8A8C`, and `$80:8AB5` attack paths because all three
  call `$80:8A43` immediately before `$80:8904`.
- Does not change enemy/NPC stat blocks, weapon table damage/range/class, hit
  chance, firing cadence, ammo, or armor.

### How to retune

1. Change `SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL` in
   `tools/shadowrun_native.c` (the only percentage constant).
2. For a different rounding policy, edit the `(scaled + 50u) / 100u` line in
   `sr_firearms_damage_wrapper()`:
   - floor: `scaled / 100u`
   - nearest (current): `(scaled + 50u) / 100u`
   - ceiling: `(scaled + 99u) / 100u`
3. For multiplicative/compounding scaling, replace the `scaled` expression
   with the desired recurrence/base; keep the `gen_808A43()` call after the
   adjustment so the stock accuracy clamp still runs.
4. To change which weapon classes benefit, edit the `cls < 4u || cls == 6u`
   guard to mirror the `$80:8904` class branch.
5. Update this file, `README.md`, and `docs/WEAPONS_ARMOR.md` with the new
   numbers, then rebuild and test:
   - `bash tools/phase9_native.sh` (strict native scenario parity; scenarios
     that do not fire a gun stay unchanged)
   - a live/windowed shot check (the wrapper is exercised only when a shot is
     resolved; verify base/boosted damage and target health change)
   - cross-builds via `VERSION=vX.Y.Z bash tools/build_windows_native.sh` and
     `VERSION=vX.Y.Z bash tools/build_macos_native.sh` for a release.
