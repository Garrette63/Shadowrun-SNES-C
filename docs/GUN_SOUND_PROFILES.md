# Damage-scaled gunshot sound profiles

## Goal

Make firearm effects punchier and deeper (more low-end) while scaling the
enhancement with the firing weapon's stock damage so stronger weapons sound
noticeably heavier, and give individual guns some character: the Uzi should be
brighter/tighter with less bass, and the pistol family should spread across
distinct profiles instead of sharing one sound. The enhancement must not change
gameplay state, firing timing, or headless parity.

## Stock gunfire path

The native attack setup routine `$80:8860` (called from the firearm attack
paths `$80:8A51` / `$80:8A8C`) reads the firing runner's equipped weapon row at
`$7E:3C2E`:

- offsets `3-4` (`$7E:3C31 + runner * 8`): weapon item actor type
- offset `5` (`$7E:3C33 + runner * 8`): weapon class
- offset `6` (`$7E:3C34 + runner * 8`): damage
- offset `7` (`$7E:3C35 + runner * 8`): range

The wrapper resolves the exact **weapon item kind** through the same tables the
game uses: `$80:9683` maps the actor's kind (`$1526 + actor slot`) to a runner
index (`X * 4 = equipment row offset`), the weapon type word comes from
`$7E:3C31 + X*4`, and `$8D:B031[weapon type]` holds the item kind at entry
offset `3`. This distinguishes weapons that share damage/class values (for
example Beretta vs Zip-Gun vs Colt all have damage 3 / class 6) and separates
the Uzi from HK 277/AS-7 when Assault Auto promotes them to automatic class 1.

It stores the class in DP `$A2`, **damage in DP `$A5`**, and range in DP `$A8`,
then calls the shared SFX helper `$80:88EB` with the class sound-table byte
offset:

| Weapon class | Sound-table offset | Mapped SPC SFX entry |
|---:|---:|---:|
| `0` heavy/single-shot | `0x0C` | `0x06` |
| `1` automatic | `0x40` | `0x24` |
| `6` light/pistol | `0x0E` | `0x07` |

`$80:C483` maps the doubled script sound index (the byte offset passed in A) to
the SPC entry ID. `$80:88EB` saves DP `$00`/`$02`, calls the shared sound
dispatcher `$80:C43E`, and restores DP afterwards. `$80:C43E`:

1. sends command `0x06` with the positioned L/R volume result of `$80:C3E6`
   (the SPC driver loads ARAM `$29`/`$2A`);
2. optionally sends command `0x0F` (priority/handshake);
3. sends command `0x05` with `0xFF00 | mapped_sfx_entry`.

The SPC driver's 16-byte SFX entries start at ARAM table pointer
`$19`/`$1A`; entry pitch is the little-endian word at offset `+2/+3`. Current
stock entries observed in game:

| SFX | Entry pitch | Example stock entry bytes |
|---:|---:|---|
| `0x06` heavy | `0x03E8` (1000) | `00 ff e8 03 02 00 00 6c 00 12 00 12 1a 00 00 00` |
| `0x07` light | `0x068B` (1675) | `00 ff 8b 06 02 00 00 6c 00 12 00 12 1a 00 00 00` |
| `0x24` auto | `0x03AA` (938) | `00 ff aa 03 03 fe e0 7f ff 1b 00 12 1b 00 00 00` |

Some unrelated game sounds also resolve to `0x06` (for example scripted
effects using the same table row). The pending-shot marker is therefore
required: only commands matched to a real `$80:88EB` firearm call are tweaked.

## Implementation

### Game-layer marker (`tools/shadowrun_native.c`)

`sr_gun_sound_wrapper()` replaces `$80:88EB` in the function table:

- reads `A` (weapon-class sound-table offset) and DP `$A5` (weapon damage);
- resolves the firing runner's weapon kind from the equipment row / actor table;
- maps the offset to SFX entry `0x06`, `0x07`, or `0x24`;
- records `{sfx_id, damage, weapon_kind, frame}` in an 8-entry pending queue
  (16-frame expiry, same pattern as the Orc/Troll death markers);
- calls the original `gen_8088EB()`, so emulated timing and game state are
  unchanged.

`sr_gun_sound_take(sfx_id, &damage, &weapon_kind)` consumes the oldest matching
marker when the platform receives the corresponding command `0x05`.

### Sound-layer tweak (`third_party/snesrecomp/src/platform_sdl.c`)

The existing death-profile ARAM edit was generalized into a single temporary
SFX tweak (`enhanced_sfx_tweak_apply` / `enhanced_sfx_tweak_restore`) shared by
the death and gunshot profiles:

- scale pitch bytes `entry+2/+3` down for heavier/darker guns (or up for the
  brighter Uzi / some light pistols);
- scale ARAM `$29`/`$2A` positioned L/R volume up, clamped at `0x7F` and never
  lowered;
- restore both before the next SPC command (the previous command's handshake
  echo proves it was consumed) and after the frame's APU catch-up.

Base damage curve (damage clamped to `3..20`, `t = damage - 3`):

| Weapon damage | Base pitch multiplier | Base positioned volume multiplier |
|---:|---:|---:|
| 3 | `0.9300x` | `1.2000x` |
| 4 | `0.9153x` | `1.2353x` |
| 6 | `0.8859x` | `1.3059x` |
| 8 | `0.8565x` | `1.3765x` |
| 10 | `0.8271x` | `1.4471x` |
| 20 | `0.6800x` | `1.8000x` |

Integer form: `base_pitch = 15810 - 250 * t` over `17000`;
`base_vol = 20400 + 600 * t` over `17000`.

Per-weapon modifiers are expressed as a percentage of that damage-scaled base
curve. The resolved weapon kinds come from the item kind table (`$8C:EFB0`
entries):

| Weapon (kind) | Pitch modifier | Volume modifier | Resulting profile at its damage |
|---|---:|---:|---|
| Uzi III SMG (`0x00EE`) | `118%` | `96%` | damage 8: `1.0107x` / `1.3214x` — brighter/tighter, much less bass than the heavy curve |
| Beretta Pistol (`0x00A8`) | `100%` | `100%` | damage 3: `0.9300x` / `1.2000x` |
| Zip-Gun (`0x00B6`) | `115%` | `90%` | damage 3: `1.0695x` / `1.0800x` — bright and light |
| Colt L36 (`0x0112`) | `96%` | `105%` | damage 3: `0.8928x` / `1.2600x` |
| Fichetti L. Pistol (`0x00CC`) | `106%` | `104%` | damage 4: `0.9702x` / `1.2847x` |
| Viper H. Pistol (`0x00A9`) | `94%` | `118%` | damage 4: `0.8604x` / `1.4576x` |
| Warhawk H. Pistol (`0x00CD`) | `90%` | `125%` | damage 6: `0.7973x` / `1.6324x` |
| T-250 / HK 277 / AS-7 / unknown | `100%` | `100%` | pure damage curve (for example T-250 dmg 8 `0.856x/1.376x`, HK dmg 10 `0.827x/1.447x`, AS-7 dmg 20 `0.680x/1.800x`) |

Integer form: `pitch_num = base_pitch * pitch_pct` and
`vol_num = base_vol * vol_pct`, both over `17000 * 100`. Damage still scales
each weapon's profile (for example an enemy Uzi row at damage 5 gets
`1.0627x` / `1.2198x` while the player Uzi at damage 8 gets `1.0107x` /
`1.3214x`).

The lower-pitch profiles deepen the sample and extend its decay; the Uzi and
bright pistols move pitch toward/above stock for a tighter, less bassy shot;
the volume boost makes the attack punchier. The existing Enhanced Sound output
stage still adds its global low-shelf bass lift on top.

The profile is active only in live play while **Options → Enhanced Sound** is
ON, or when forced for diagnostics. Overrides:

- `SMK_GUN_SOUND=1`: force on, including headless diagnostics.
- `SMK_GUN_SOUND=0`: force off for A/B comparison.

By default headless/scripted parity runs do not apply the tweak, keeping the
framebuffer/WRAM baselines byte-identical.

## Verification

- `bash tools/phase9_native.sh`: all five strict-native scenarios pass with
  `fallback=0` (headless output unchanged).
- Headless firing runs loaded from save states and driven by an A-button pad
  script confirmed the marker/entry pairing:
  - slot 10 light pistol: offset `0x0E` -> SFX `0x07`, damage `3`;
  - slot 6 heavy weapon: offset `0x0C` -> SFX `0x06`, damage `8`;
  - slot 1 automatic weapon: offset `0x40` -> SFX `0x24`, damage `10` (and a
    later shot at damage `5`);
  - slot 7 heavy weapon: SFX `0x06`, damage `8`.
- `--audio-dir` raw PCM dumps with `SMK_GUN_SOUND=0` vs `1` differ only when
  the gunshot is active (for example slot 10 frames 60–90 and slot 6 frames
  60–95), with these boosted samples louder (and lower in pitch for the
  heavier/pistol profiles).
- At a later frame after the shot, ARAM `$29`/`$2A` and the `0x06`/`0x07`/`0x24`
  entry pitch fields match the stock run exactly; the remaining ARAM deltas
  are confined to the high-address DSP echo/work region holding the altered
  shot tail.
- Windowed-path test using SDL's dummy video/audio drivers with
  `SMK_FULL_SPEED=0`: the live default (Enhanced Sound ON) vs
  `SMK_GUN_SOUND=0` differs only from the shot onset while the final WRAM
  checksum is identical, confirming the live-only default enables the profile.
- With `SMK_GUN_SOUND` unset in headless mode, slot 7 audio dumps are
  byte-identical to `SMK_GUN_SOUND=0`.
- Per-weapon profile/kind verification by patching the firing runner row in a
  headless slot-1 copy and firing with each weapon kind:
  - Uzi `0x00EE` damage 8 -> `sfx 0x24`, pitch `1.011x`, volume `1.321x`;
  - Beretta `0x00A8` damage 3 -> `0.930x/1.200x`;
  - Zip-Gun `0x00B6` damage 3 -> `1.069x/1.080x`;
  - Colt L36 `0x0112` damage 3 -> `0.893x/1.260x`;
  - Fichetti `0x00CC` damage 4 -> `0.970x/1.285x`;
  - Viper `0x00A9` damage 4 -> `0.860x/1.458x`;
  - Warhawk `0x00CD` damage 6 -> `0.797x/1.632x`;
  - T-250 `0x00AB` damage 8 -> pure curve `0.856x/1.376x`;
  - HK 277 `0x00AA` damage 10 -> pure curve `0.827x/1.447x`;
  - AS-7 `0x00CE` damage 20 -> pure curve `0.680x/1.800x`.
- Raw PCM comparison for the Uzi (`SMK_GUN_SOUND=0` vs `1`) shows a
  zero-crossing-rate ratio above 1 (mean ~`1.046` during active frames),
  confirming the new shot is brighter/higher-pitched (less bass) relative to
  stock; the heavy profiles remain below 1.
- The test save in slot 8 was used to equip the Uzi through the real
  START -> Weapon -> Use menu flow and fire it; the resolved kind stayed
  `0x00EE`, and both player (damage 8) and another runner's Uzi row (damage 5)
  applied the expected scaled Uzi profile. Zip-Gun and Warhawk equips through
  the same menu flow were also verified.
