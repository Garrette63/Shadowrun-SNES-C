# Weapons and Armor Reference

This is the extracted weapon/armor data for the SNES Shadowrun ROM
(`Shadowrun (USA).sfc`).

## Where the data comes from

- **Item names/kinds**: item kind name table at `$8C:EFB0` (6-byte entries;
  `kind $00A8` = Beretta Pistol, `$00CF` = Mesh Jacket, etc.).
- **Actor types**: 7-byte actor-definition entries at `$8D:B031` (actor type is
  the byte offset; item actor types are multiples of 7). Actor kind is at
  offset 3, actor script at offset 5.
- **Weapon stats**: weapon item scripts call the shared item handler at
  script `$011` with the stats on the stack. The handler calls script command
  `$23` (`$80:8B9F`), which writes the runner-equipment row at `$7E:3C2E`
  (8 bytes per runner):
  - offsets `0-1`: armor item actor type
  - offset `2`: armor rating
  - offsets `3-4`: weapon item actor type
  - offset `5`: weapon class/kind (`0` heavy/single-shot, `1` automatic,
    `6` light/pistol)
  - offset `6`: damage
  - offset `7`: range
- **Armor rating**: armor scripts call the shared handler at script `$320`,
  which calls command `$34` (`$80:8B16`) and writes the armor actor type and
  rating into the same runner row.
- **Shop stock and purchase prices**: shop items are display-case actors
  placed in three shop maps: "Gun Case" actors (kind `$00A7`) in maps 76 and
  380, and "Talisman Case" actors (kind `$00A3`) in map 79. Each case's actor
  script is a tiny wrapper that pushes
  `[mode, item actor type, purchase price, stock/text id, case actor slot]` and
  calls the shared handler at script `$28C` (`$52 $8C $02`). Exactly 20
  wrapper scripts call `$28C` (listed under "Shop logic and availability"
  below). The handler deducts the price with command `$BE` (`$80:CCF0`) and
  shows dialog text through command `$C7` (`$80:FE8B`), whose message ids index
  the text-pointer table at `$80:D980`.
- **Shop item state**: `$28C` reads/writes per-actor-type 5-byte state records
  through the 16-bit data word at `$8D:B032[actor type]` (actor-def entry
  offset 1). `record+1` bit 0 is the out-of-stock flag, `record+2` is a
  purchase counter (grenades), and the word at `record+3` is a spawn/state
  marker (`$FFFF` = spawnable, `$08B2` = acquired, `$0BAD` = sold to vendor).
- **Vendor sell values**: script `$1E3` is the vendor sell flow; it maps 17
  item actor types to the amount added to the player's Nuyen (command `$98`,
  `$80:CCAB`) and refuses unmatched types with text 293.

Two items have two shop variants, with different prices: Viper H. Pistol and
T-250 Shotgun.

## What "Range" means

`Range` is the byte at runner-equipment row offset 7 (`$7E:3C35`). It is not a
literal maximum distance in tiles. The attack resolver (`$80:8904`, called from
`$80:8A51` / `$80:8A8C`) loads it into DP `$A8` (sign-extended by `$80:88B0`)
and uses it as a positive to-hit modifier for firearm classes 0/1/6. After the
line-of-sight check (`$81A25F`), it rolls a random value 0..7 (`$80:C4EF` with
argument 8) and computes:

```text
roll - 1 - max(FirearmsSkill - 2, 0) - range
```

A negative result hits (calls the damage routine at `$80:8691`); a
non-negative result takes the miss/effect path. Equivalently, for firearm
classes 0/1/6:

```text
hit if roll <= max(FirearmsSkill - 2, 0) + range
```

with `roll` uniform in 0..7, so the hit chance is
`min(8, max(FirearmsSkill - 2, 0) + range + 1) / 8`. Higher Range is better:
with Firearms skill 1 (effective base 0), Range 0 = 1/8, Range 1 = 2/8,
Range 2 = 3/8, Range 3 = 4/8, and Range 6 = 7/8. The separate proximity check
(`|dx|`, `|dy|`, `|dz| < $40`) applies only to the close/melee weapon classes
4/5, not to the firearms in the table above.

### Native Firearms skill damage bonus

The native port adds a damage bonus on top of the stock accuracy formula: each
raw Firearms skill level adds 5% of the weapon's base damage, additive with
other levels:

```text
damage = round(weapon damage * (1 + 0.05 * FirearmsSkill))
```

The bonus is applied before the damage roll (`1..damage`) and armor subtraction,
rounded to the nearest whole point. Only the ranged classes handled by
`$80:8904` (0/1/2/3/6) receive it; melee classes 4/5 do not. The implementation
is `sr_firearms_damage_wrapper()` around `$80:8A43` in
`tools/shadowrun_native.c`, which reads the raw skill from DP `$AB` before the
stock `max(skill - 2, 0)` accuracy clamp and scales DP `$A5`; the percentage is
`SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL`. See `docs/BALANCE_TUNING.md` for the
full balance-change record, worked examples, and instructions for retuning the
percentage or rounding rule.

## Shop logic and availability

Shop stock is attached to map placements, not to a global inventory table.
Each display-case actor in a shop map runs a wrapper script that calls `$28C`.
The 20 stock wrappers and their map placements are:

| Map | Case actor | Wrapper | Item | Price | Text id |
|---:|---:|---|---|---:|---:|
| 76 | `$0FE3` | `$301` | Colt L36 Pistol | 500 | 40 |
| 76 | `$0FEA` | `$313` | Fichetti L. Pistol | 2,000 | 41 |
| 76 | `$0FDC` | `$307` | Viper H. Pistol | 4,000 | 42 |
| 76 | `$1030` | `$316` | Warhawk H. Pistol | 9,000 | 44 |
| 76 | `$101B` | `$30F` | T-250 Shotgun | 15,000 | 45 |
| 76 | `$1029` | `$30C` | Mesh Jacket | 5,000 | 56 |
| 76 | `$1022` | `$2F0` | Grenade (`mode = -1`) | 100 | 35 |
| 380 | `$1006` | `$0B4` | Viper H. Pistol | 3,000 | 43 |
| 380 | `$0FFF` | `$0B9` | T-250 Shotgun | 12,000 | 46 |
| 380 | `$1037` | `$0BD` | Uzi III SMG | 30,000 | 49 |
| 380 | `$103E` | `$0C0` | HK 277 A. Rifle | 24,000 | 48 |
| 380 | `$104C` | `$0C9` | Bulletproof Vest | 8,000 | 52 |
| 380 | `$1045` | `$0CE` | Concealed Jacket | 13,000 | 53 |
| 380 | `$100D` | `$0CF` | Partial Bodysuit | 20,000 | 54 |
| 380 | `$0FF1` | `$0D0` | Full Bodysuit | 30,000 | 55 |
| 380 | `$0FF8` | `$0C7` | Grenade (`mode = -1`) | 80 | 36 |
| 380 | `$1014` | `$14C` | AS-7 A. Cannon | 40,000 | 50 |
| 79 | `$024C` | `$340` | Potion Bottles | 3,000 | 257 |
| 79 | `$025A` | `$348` | Black Bottle | 6,000 | 258 |
| 79 | `$0253` | `$34E` | Stake | 2,500 | 259 |

The text id is the value passed as the message id to command `$C7`; for example
id 48 decodes to `'Heckler Koch 277' assault rifle - 24,000 nuyen.`, id 254 to
`The case is empty.`, id 256 to `Out of stock:`, and id 2 to `Not enough money!`.

The handler's state checks are:

- **Out of stock** — `record+1` bit 0 of the item's actor type (read by command
  `$BA`, `$80:CAFB`). When set, `$28C` shows text id 256 (`Out of stock:`) and
  returns to its idle loop; the purchase path is never reached.
- **Case empty** — `record+1` bit 0 of the *case actor* (read by command `$02`,
  `$80:CA0A`). A normal purchase (`mode = 0`) sets it with command `$33`
  (`$80:CA84`), so later interactions with that case show text 254
  (`The case is empty.`).
- **Purchase counter** — `record+2` (command `$C6`). If it is >= 6 the handler
  refuses with text 37 (`You can't carry any more grenades!`) and refunds the
  price. Only grenades (`mode = -1`) increment it (command `$26`, `$80:9D6F`,
  clamped at 6); other items mark the case empty instead.
- **Spawn/state word** — `record+3`: the map loader only spawns an actor whose
  word is `$FFFF` (`$80:A39D`), and `$28C` writes `$08B2` via command `$74`
  (`$80:CBC7`) after a purchase. The vendor sell script writes `$0BAD`.

### Gear that never goes on sale

Four shop-style texts exist in the `$80:D980` message table but no wrapper
script uses them:

| Text id | Text | Status |
|---:|---|---|
| 38 | `'Beretta 101T' pistol.` | No stock case. Used only as the world-item description by script `$1BF`. |
| 39 | `Old zip-gun.` | No stock case. |
| 47 | `'Heckler Koch 277' assault rifle - 28,000 nuyen.` | No stock case; the only HK 277 entry is the 24,000 one in map 380. |
| 51 | `Black Leather Jacket - 1,000 nuyen.` | No stock case. |

So the Beretta Pistol (`$A8`), Zip-Gun (`$B6`), Leather Jacket (`$B7`) and the
28,000-Nuyen HK 277 variant are written up as shop text but never appear for
sale: there is no wrapper script and no case actor placement for them.

### Out-of-stock gating

At new-game initialization the out-of-stock bit (`record+1` bit 0) is set for
six of the map-380 items:

- HK 277 (`$0BF3`)
- Bulletproof Vest (`$18A3`)
- Concealed Jacket (`$1696`)
- Partial Bodysuit (`$0770`)
- Full Bodysuit (`$129F`)
- AS-7 A. Cannon (`$1B5F`)

Event scripts clear the bit (command `$4B`, `$80:CB9B`, AND mask `$FE`):

- `$234` (placed in maps 75 and 179) clears HK 277 and Partial Bodysuit.
- `$38A` (map 162) clears Full Bodysuit and AS-7 and queues a transition to map
  426.
- `$025` (maps 395 and 426) clears Concealed Jacket.

No script clears the bit for the **Bulletproof Vest** (`$18A3`). Its case is
placed in map 380 (entry 5, wrapper `$0C9`), but `$28C` always takes the
`Out of stock:` branch, so the vest never actually goes on sale in the
unmodified game.

The native port fixes this in `tools/shadowrun_native.c`: every NMI clears bit
0 of the vest's state record (record `$7E:381E`, byte `record+1`, resolved at
runtime from the actor-def table at `$8D:B031`), so the map-380 case can always
sell the Bulletproof Vest.

### Selling

Script `$1E3` is the vendor sell flow. It matches 17 specific item actor types
and pays the amount added to the player's Nuyen (command `$98`, `$80:CCAB`).
An item actor type with no branch keeps the default `$CADD` marker and shows
text 293 (`I've got a bad feeling about this, no DEAL!`) without paying. There
is no branch for the Zip-Gun (`$0000` actor type) or for the Grenade (`$105A`),
and several alternate item actor variants are also absent from the list.

## Weapons

Cost is the shop purchase price. Sell is the amount a vendor pays when the
player sells that item. Weapon class is the internal class byte described
above.

| Weapon | Kind | Class | Damage | Range | Sold by vendor? | Cost | Sell |
|---|---:|---:|---:|---:|---|---:|---:|
| Beretta Pistol | `$A8` | 6 | 3 | 1 | No | — | 200 |
| Viper H. Pistol | `$A9` | 0 | 4 | 2 | Yes (two shops) | 3,000 / 4,000 | 1,300 / 2,000 |
| HK 277 A. Rifle | `$AA` | 0 | 10 | 2 | Yes (map 380; out of stock until `$234`) | 24,000 | 11,000 |
| T-250 Shotgun | `$AB` | 0 | 8 | 2 | Yes (two shops) | 12,000 / 15,000 | 6,000 / 7,500 |
| Zip-Gun | `$B6` | 6 | 3 | 0 | No | — | — |
| Fichetti L. Pistol | `$CC` | 6 | 4 | 1 | Yes | 2,000 | 1,000 |
| Warhawk H. Pistol | `$CD` | 0 | 6 | 2 | Yes | 9,000 | 4,000 |
| AS-7 A. Cannon | `$CE` | 0 | 20 | 6 | Yes (map 380; out of stock until `$38A`) | 40,000 | 20,000 |
| Uzi III SMG | `$EE` | 1 | 8 | 3 | Yes | 30,000 | 14,000 |
| Colt L36 Pistol | `$112` | 6 | 3 | 1 | Yes | 500 | 200 |

Notes:

- The Uzi is the only weapon authored with class `1` (automatic). The
  Assault Rifle (`HK 277`) and Assault Cannon (`AS-7`) are authored as class
  `0` (heavy/single-shot); the optional "Assault Auto" setting promotes them
  to class `1` in the native port.
- Beretta Pistol, Zip-Gun, and Leather Jacket are not present in any shop
  purchase stock entry. Shop text ids 38 (`'Beretta 101T' pistol.`), 39
  (`Old zip-gun.`) and 51 (`Black Leather Jacket - 1,000 nuyen.`) exist in the
  text table but have no stock wrapper/actor placement. Text id 47 is a second,
  never-used HK 277 price line (`28,000 nuyen.`); only the 24,000 entry exists.
- Grenade (`$B9`) is a separate throwable/explosive item, not in the firearm
  list; it is sold by vendors for 80/100. It is not in the script `$1E3`
  sell-value list, so no standard vendor sell value is listed there (selling a
  grenade hits the script's default branch and is refused).

## Armor

| Armor | Kind | Armor rating | Sold by vendor? | Cost | Sell |
|---|---:|---:|---|---:|---:|
| Leather Jacket | `$B7` | 1 | No | — | 1,000 |
| Mesh Jacket | `$CF` | 2 | Yes | 5,000 | 2,500 |
| Bulletproof Vest | `$D0` | 3 | Yes (original game always out of stock; native port clears the flag) | 8,000 | 3,000 |
| Concealed Jacket | `$D1` | 4 | Yes (map 380; out of stock until `$025`) | 13,000 | 6,000 |
| Partial Bodysuit | `$D2` | 5 | Yes (map 380; out of stock until `$234`) | 20,000 | 9,000 |
| Full Bodysuit | `$D3` | 6 | Yes (map 380; out of stock until `$38A`) | 30,000 | 15,000 |

## Raw script references

- Weapon item scripts:
  - Beretta / Colt L36: `$34F`
  - Viper: `$0AA`
  - HK 277: `$16C`
  - T-250: `$01F`
  - Zip-Gun: `$218`
  - Fichetti: `$286`
  - Warhawk: `$29A`
  - AS-7: `$315`
  - Uzi: `$1A7`
- Armor item scripts:
  - Leather: `$354` (calls armor handler for rating 1 via `$292`)
  - Mesh: `$1A8`
  - Bulletproof: `$0A5`
  - Concealed: `$19C`
  - Partial: `$2BA`
  - Full: `$1BE`
- Shop stock wrappers: `$0B4`, `$0B9`, `$0BD`, `$0C0`, `$0C7`, `$0C9`,
  `$0CE`, `$0CF`, `$0D0`, `$14C`, `$2F0`, `$301`, `$307`, `$30C`, `$30F`,
  `$313`, `$316`, `$340`, `$348`, `$34E`.
- Vendor sell flow: script `$1E3` (also contains the sell values).
- Out-of-stock unlock scripts: `$234` (HK 277, Partial Bodysuit), `$38A`
  (Full Bodysuit, AS-7), `$025` (Concealed Jacket). No unlock script exists for
  the Bulletproof Vest.
- Shop message text table: `$80:D980` (points into the text bank at
  `$9D`/`$9E`; used by command `$C7` at `$80:FE8B`).
- Shared handlers: item/weapon/armor handler `$011` and `$320`; shop purchase
  handler `$28C`; weapon-set command `$23`; armor-set command `$34`;
  money subtract command `$BE`; money add command `$98`.
