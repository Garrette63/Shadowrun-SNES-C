#!/usr/bin/env python3
"""Generate lying enemy corpse art for every valid actor sprite kind.

Run from anywhere with:

    python3 tools/gen_enemy_corpse_art.py

Inputs:
  - Shadowrun (USA).sfc in the repository root;
  - the actor definition table at $8D:B031 (actor kinds and scripts);
  - kind frame lists at $8C:ED8A, frame records/piece lists, and palettes
    at $8D:F1CC + key * 32.

Output:
  - tools/shadowrun_enemy_corpse_art.h (deterministic; do not hand-edit).
    tools/shadowrun_native.c consumes this header and its block layout.

The stock generic corpse is replaced for all enemy actor types that leave a
body.  Each distinct living enemy sprite art set (identified by its front/back
piece-list words) gets a 32-block animated corpse: four glitch stages for the
face-up (front sprite) and face-down (back sprite) variants, each split into
left/right 16x16 cells.  The Massive Orc art set is already hand-authored in
shadowrun_corpse_art.h and is kept as art set 0.

Block order is half-major and must match sr_corpse_set_piece_pose() in
shadowrun_native.c:

    blocks 0-7    L0..L3   face-up left half stages 0..3
    blocks 8-15   R0..R3   face-up right half stages 0..3
    blocks 16-23  FL0..FL3 face-down left half stages 0..3
    blocks 24-31  FR0..FR3 face-down right half stages 0..3

Each block is two 32-byte 4bpp tiles = one 16x8 strip; a stage cell is a top
block and a bottom block.  build_art_set() decodes its own encoded blocks back
through this layout and asserts they match the intended stage grids, so a
stage-major or top/bottom ordering mistake fails generation instead of
shipping garbled art.

The generated tile blocks are addressed with virtual tile words in two source
banks/ranges that no live piece list uses.  The native tile-upload wrapper
substitutes these blocks from s_enemy_corpse_tiles before they reach VRAM, so
no extra ROM space is needed.
"""
import random
import re
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ROM_PATH = ROOT / "Shadowrun (USA).sfc"
NATIVE_PATH = ROOT / "tools" / "shadowrun_native.c"
OUT_PATH = ROOT / "tools" / "shadowrun_enemy_corpse_art.h"

BLOCKS_PER_SET = 32
TARGET_HEIGHT = 14
# Preserve the existing Massive Orc palette choice for kinds $000A/$0061;
# kind $00D4 shares the same orc sprite art but has its own living palette.
PALETTE_KEY_OVERRIDE = {0x000A: 0x06, 0x0061: 0x06, 0x00D4: 0x1C}


def rom_offset(bank, addr):
    return (((bank & 0x7F) << 15) | (addr & 0x7FFF)) & (len(ROM) - 1)


def rd16(off):
    return struct.unpack_from("<H", ROM, off)[0]


def decode_tile(data):
    grid = [[0] * 8 for _ in range(8)]
    for y in range(8):
        p0, p1 = data[2 * y], data[2 * y + 1]
        p2, p3 = data[16 + 2 * y], data[16 + 2 * y + 1]
        for x in range(8):
            bit = 7 - x
            grid[y][x] = (((p0 >> bit) & 1) |
                          (((p1 >> bit) & 1) << 1) |
                          (((p2 >> bit) & 1) << 2) |
                          (((p3 >> bit) & 1) << 3))
    return grid


def encode_tile(grid):
    out = bytearray(32)
    for y in range(8):
        p0 = p1 = p2 = p3 = 0
        for x in range(8):
            value = grid[y][x]
            bit = 7 - x
            p0 |= ((value >> 0) & 1) << bit
            p1 |= ((value >> 1) & 1) << bit
            p2 |= ((value >> 2) & 1) << bit
            p3 |= ((value >> 3) & 1) << bit
        out[2 * y] = p0
        out[2 * y + 1] = p1
        out[16 + 2 * y] = p2
        out[17 + 2 * y] = p3
    return bytes(out)


def decode_block_bytes(data):
    grid = [[0] * 16 for _ in range(8)]
    for half in range(2):
        tile = decode_tile(data[half * 32:(half + 1) * 32])
        for y in range(8):
            for x in range(8):
                grid[y][half * 8 + x] = tile[y][x]
    return grid


def decode_block(off):
    return decode_block_bytes(ROM[off:off + 64])


def encode_block(grid):
    left = [[grid[y][x] for x in range(8)] for y in range(8)]
    right = [[grid[y][x + 8] for x in range(8)] for y in range(8)]
    return encode_tile(left) + encode_tile(right)


def frame_list(kind):
    table = rom_offset(0x8C, 0xED8A)
    list_ptr = rd16(table + 2 * kind)
    list_off = rom_offset(0x8C, list_ptr)
    first = rd16(list_off)
    count = (first - list_ptr) // 2
    return [rd16(list_off + 2 * i) for i in range(count)]


def parse_frame(frame_ptr):
    off = rom_offset(0x8C, frame_ptr)
    header = list(ROM[off:off + 8])
    offsets = list(ROM[off + 8:off + 16])
    steps = header[1] or 1
    tables = []
    for face in range(8):
        start = off + 8 + offsets[face]
        tables.append([rd16(start + 2 * step) for step in range(steps)])
    return header, offsets, tables


def render_face(kind, face):
    frame_ptr = frame_list(kind)[0]
    header, _, tables = parse_frame(frame_ptr)
    word = tables[face][0]
    bank = 0x9C if (word & 0x8000) else 0x9B
    piece_off = rom_offset(bank, (word & 0x7FFF) | 0x8000)
    count = ROM[piece_off]
    cells = [(rd16(piece_off + 1 + 4 * c), rd16(piece_off + 3 + 4 * c))
             for c in range(count)]
    trailer = piece_off + 1 + 4 * count
    grid_size = ROM[trailer + 2]
    rows, cols = grid_size >> 4, grid_size & 0x0F
    flags = ROM[trailer + 3:trailer + 3 + count]
    canvas = [[0] * 64 for _ in range(64)]
    cell_index = 0
    for col in range(cols):
        for row in range(rows):
            if cell_index >= count:
                break
            flag = flags[cell_index] if cell_index < len(flags) else 0
            cell = cells[cell_index]
            cell_index += 1
            if flag & 0x20:
                continue
            for word, dy in ((cell[0], 0), (cell[1], 8)):
                bank = 0x8E + (word & 0x3F)
                addr = word & 0xFFC0
                block = decode_block(rom_offset(bank, addr))
                for y in range(8):
                    for x in range(16):
                        px = block[y][x]
                        if not px:
                            continue
                        xx = col * 16 + x
                        yy = row * 16 + dy + y
                        if flag & 0x40:
                            xx = col * 16 + (15 - x)
                        if flag & 0x80:
                            yy = row * 16 + (15 - (dy + y))
                        if 0 <= xx < 64 and 0 <= yy < 64:
                            canvas[yy][xx] = px
    return canvas, header


def lying_base(kind, face):
    canvas, header = render_face(kind, face)
    xs = [x for y in range(64) for x in range(64) if canvas[y][x]]
    ys = [y for y in range(64) for x in range(64) if canvas[y][x]]
    x0, x1, y0, y1 = min(xs), max(xs), min(ys), max(ys)
    crop = [[canvas[y][x] for x in range(x0, x1 + 1)]
            for y in range(y0, y1 + 1)]
    h, w = len(crop), len(crop[0])
    # Rotate 90 degrees clockwise: head right, feet left.
    rotated = [[crop[h - 1 - x][y] for x in range(h)] for y in range(w)]
    rh, rw = len(rotated), len(rotated[0])
    # Never upscale: the lying body must not be larger than the living sprite.
    target_w = min(32, rw)
    target_h = min(TARGET_HEIGHT, rh)
    out = [[0] * 32 for _ in range(16)]
    xoff = (32 - target_w) // 2
    yoff = (16 - target_h) // 2
    for y in range(target_h):
        sy = min(rh - 1, int(y * rh / target_h))
        for x in range(target_w):
            sx = min(rw - 1, int(x * rw / target_w))
            out[yoff + y][xoff + x] = rotated[sy][sx]
    return out, header


def shift_row(row, delta):
    if delta > 0:
        return [0] * delta + row[:-delta]
    if delta < 0:
        return row[-delta:] + [0] * (-delta)
    return row[:]


def glitch(base, stage, seed, bright):
    if stage == 0:
        return [row[:] for row in base]
    rng = random.Random(seed)
    out = [row[:] for row in base]
    shift_prob = [0.0, 0.25, 0.50, 0.75][stage]
    for y in range(16):
        if rng.random() < shift_prob:
            out[y] = shift_row(out[y], rng.choice([-2, -1, 1, 2]))
    drop_prob = [0.0, 0.04, 0.10, 0.18][stage]
    for y in range(16):
        for x in range(32):
            if out[y][x] and rng.random() < drop_prob:
                out[y][x] = 0
    count = [0, 6, 14, 24][stage]
    for _ in range(count):
        y = rng.randrange(16)
        x = rng.randrange(32)
        if rng.random() < 0.5:
            out[y][x] = bright
        else:
            for xx in range(x, min(32, x + rng.randint(2, 4))):
                out[y][xx] = bright
    return out


def palette_colors(key):
    off = rom_offset(0x8D, 0xF1CC + key * 32)
    colors = []
    for i in range(16):
        c = rd16(off + 2 * i)
        colors.append(((c & 31) * 8, ((c >> 5) & 31) * 8, ((c >> 10) & 31) * 8))
    return colors


def build_art_set(kind, palette_key, front_face, back_face):
    colors = palette_colors(palette_key)
    bright = max(range(1, 16), key=lambda i: sum(colors[i]))
    blocks = []
    expected_stages = []
    for face in (front_face, back_face):
        base, _ = lying_base(kind, face)
        stages = [glitch(base, stage, 0x1234 + kind * 17 + face * 31 + stage * 101,
                         bright) for stage in range(4)]
        expected_stages.append(stages)
        # Half-major order expected by sr_corpse_set_piece_pose(): all four
        # stages of the left half (L0..L3), then all four of the right half
        # (R0..R3); same for face-down (FL0..FL3, FR0..FR3).
        for half in range(2):
            x0 = half * 16
            for stage in range(4):
                grid = stages[stage]
                left = [[grid[y][x0 + x] for x in range(16)] for y in range(16)]
                top = [row[:] for row in left[:8]]
                bottom = [row[:] for row in left[8:]]
                blocks.append(encode_block(top))
                blocks.append(encode_block(bottom))
    assert len(blocks) == BLOCKS_PER_SET
    # Round-trip every encoded block through the exact layout used by
    # sr_corpse_set_piece_pose().  This catches block-order, top/bottom, and
    # tile-encoding mistakes before a garbled header can be written.
    for face_index, stages in enumerate(expected_stages):
        face_base = face_index * 16
        for stage in range(4):
            got = [[0] * 32 for _ in range(16)]
            for half, half_off in ((0, face_base), (1, face_base + 8)):
                block_off = half_off + stage * 2
                top = decode_block_bytes(blocks[block_off])
                bottom = decode_block_bytes(blocks[block_off + 1])
                for y in range(8):
                    for x in range(16):
                        got[y][half * 16 + x] = top[y][x]
                        got[8 + y][half * 16 + x] = bottom[y][x]
            assert got == stages[stage], (
                f"layout round-trip failed for kind ${kind:04X} "
                f"face index {face_index} stage {stage}")
    return blocks


def collect_used_tile_blocks():
    used = set()
    for kind in range(0x200):
        try:
            table = rom_offset(0x8C, 0xED8A)
            list_ptr = rd16(table + 2 * kind)
            if list_ptr == 0:
                continue
            list_off = rom_offset(0x8C, list_ptr)
            first = rd16(list_off)
            count = (first - list_ptr) // 2
            if count <= 0 or count > 32:
                continue
            frames = [rd16(list_off + 2 * i) for i in range(count)]
        except Exception:
            continue
        for frame_ptr in frames:
            try:
                _, _, tables = parse_frame(frame_ptr)
            except Exception:
                continue
            for table in tables:
                for word in table:
                    bank = 0x9C if (word & 0x8000) else 0x9B
                    piece_off = rom_offset(bank, (word & 0x7FFF) | 0x8000)
                    if piece_off + 1 >= len(ROM):
                        continue
                    count = ROM[piece_off]
                    if count > 32 or piece_off + 1 + 4 * count > len(ROM):
                        continue
                    for c in range(count):
                        for w in (rd16(piece_off + 1 + 4 * c),
                                  rd16(piece_off + 3 + 4 * c)):
                            used.add((w & 0x3F, (w & 0xFFC0) >> 6))
    return used


def allocate_virtual_ranges(total_blocks):
    used = collect_used_tile_blocks()
    runs = []
    for low6 in range(64):
        start = None
        for block in range(1024):
            free = (low6, block) not in used
            if free and start is None:
                start = block
            if start is not None and (not free or block == 1023):
                end = block if free else block - 1
                length = end - start + 1
                if length >= 64:
                    runs.append((length, low6, start))
                start = None
    runs.sort(reverse=True)
    ranges = []
    remaining = total_blocks
    for length, low6, start in runs:
        if remaining <= 0:
            break
        take = min(length, remaining)
        ranges.append((low6, start, take))
        remaining -= take
    if remaining > 0:
        raise SystemExit(f"not enough virtual tile space: {remaining} blocks short")
    return ranges


def parse_actor_kinds():
    table = rom_offset(0x8D, 0xB031)
    kinds = set()
    for actor_type in range(0, 0x5000, 7):
        off = table + actor_type
        if off + 7 > len(ROM):
            break
        flags = ROM[off]
        rec = rd16(off + 1)
        kind = rd16(off + 3)
        script = rd16(off + 5)
        if flags == 0 and rec == 0 and kind == 0 and script == 0:
            continue
        if kind > 0x200 or script > 0x2000:
            continue
        kinds.add(kind)
    return sorted(kinds)


def choose_faces(kind):
    frames = frame_list(kind)
    if not frames:
        return None
    header, _, tables = parse_frame(frames[0])
    counts = {}
    for face in range(8):
        try:
            canvas, _ = render_face(kind, face)
            counts[face] = sum(1 for row in canvas for v in row if v)
        except Exception:
            counts[face] = 0
    nonempty = [face for face in range(8) if counts.get(face, 0) > 0]
    if not nonempty:
        return None
    front_order = [1, 0, 2, 4, 6, 3, 7, 5]
    back_order = [5, 4, 6, 0, 2, 3, 7, 1]
    front = next((f for f in front_order if f in nonempty), nonempty[0])
    back = next((f for f in back_order if f in nonempty and f != front), front)
    return header[2], front, back, (tables[front][0], tables[back][0])


def main():
    global ROM
    ROM = ROM_PATH.read_bytes()
    all_kinds = parse_actor_kinds()
    info = {}
    for kind in all_kinds:
        try:
            chosen = choose_faces(kind)
            if not chosen:
                continue
            key, front, back, sig = chosen
            info[kind] = {
                "key": key,
                "front": front,
                "back": back,
                "sig": sig,
            }
        except Exception:
            continue
    kinds = sorted(info)
    orc_sig = info[0x000A]["sig"]
    signatures = sorted({v["sig"] for v in info.values() if v["sig"] != orc_sig},
                        key=lambda sig: min(k for k, v in info.items() if v["sig"] == sig))
    sig_to_set = {orc_sig: 0}
    for index, sig in enumerate(signatures, 1):
        sig_to_set[sig] = index
    if len(signatures) + 1 > 255:
        raise SystemExit(f"too many art sets: {len(signatures) + 1}")
    total_blocks = (len(signatures) + 1) * BLOCKS_PER_SET
    virtual_ranges = allocate_virtual_ranges(total_blocks)

    tiles = bytearray()
    for sig in signatures:
        rep_kind = min(k for k, v in info.items() if v["sig"] == sig)
        palette_key = PALETTE_KEY_OVERRIDE.get(rep_kind, info[rep_kind]["key"])
        blocks = build_art_set(rep_kind, palette_key,
                               info[rep_kind]["front"], info[rep_kind]["back"])
        for block in blocks:
            assert len(block) == 64
            tiles.extend(block)

    lines = []
    lines.append("/* Generated by tools/gen_enemy_corpse_art.py; do not edit by hand. */")
    lines.append("#ifndef SHADOWRUN_ENEMY_CORPSE_ART_H")
    lines.append("#define SHADOWRUN_ENEMY_CORPSE_ART_H")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append(f"#define SR_ENEMY_CORPSE_ART_SET_COUNT {len(signatures)}u")
    lines.append(f"#define SR_ENEMY_CORPSE_BLOCKS_PER_SET {BLOCKS_PER_SET}u")
    lines.append(f"#define SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT {len(virtual_ranges)}u")
    lines.append("")
    lines.append("static const uint16_t s_enemy_corpse_virtual_low6"
                 "[SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT] = {")
    lines.append("    " + ", ".join(f"0x{low6:02X}u" for low6, _, _ in virtual_ranges))
    lines.append("};")
    lines.append("static const uint16_t s_enemy_corpse_virtual_bank"
                 "[SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT] = {")
    lines.append("    " + ", ".join(f"0x{0x8E + low6:02X}u" for low6, _, _ in virtual_ranges))
    lines.append("};")
    lines.append("static const uint16_t s_enemy_corpse_virtual_base"
                 "[SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT] = {")
    lines.append("    " + ", ".join(f"0x{base:X}u" for _, base, _ in virtual_ranges))
    lines.append("};")
    lines.append("static const uint16_t s_enemy_corpse_virtual_count"
                 "[SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT] = {")
    lines.append("    " + ", ".join(f"{count}u" for _, _, count in virtual_ranges))
    lines.append("};")
    lines.append("static const uint16_t s_enemy_corpse_virtual_start"
                 "[SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT] = {")
    starts = []
    total = 0
    for _, _, count in virtual_ranges:
        starts.append(total)
        total += count
    lines.append("    " + ", ".join(f"{start}u" for start in starts))
    lines.append("};")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    uint16_t actor_kind;")
    lines.append("    uint8_t art_set;")
    lines.append("    uint8_t palette_key;")
    lines.append("} SrCorpseKindArt;")
    lines.append("")
    lines.append(f"/* {len(signatures)} generated art sets x 32 blocks x 64 bytes.  Art set 0 is the")
    lines.append(" * hand-authored Massive Orc art in shadowrun_corpse_art.h. */")
    lines.append("static const uint8_t s_enemy_corpse_tiles"
                 "[SR_ENEMY_CORPSE_ART_SET_COUNT * SR_ENEMY_CORPSE_BLOCKS_PER_SET * 64u] = {")
    for i in range(0, len(tiles), 16):
        chunk = tiles[i:i + 16]
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")
    lines.append("")
    lines.append("/* Actor sprite kind -> generated corpse art set and living palette key. */")
    lines.append("static const SrCorpseKindArt s_corpse_kind_art[] = {")
    for kind in kinds:
        art_set = sig_to_set[info[kind]["sig"]]
        palette_key = PALETTE_KEY_OVERRIDE.get(kind, info[kind]["key"])
        lines.append(f"    {{ 0x{kind:04X}u, {art_set}u, 0x{palette_key:02X}u }},")
    lines.append("};")
    lines.append("#define SR_CORPSE_KIND_ART_COUNT "
                 "(sizeof(s_corpse_kind_art) / sizeof(s_corpse_kind_art[0]))")
    lines.append("")
    lines.append("#endif")
    OUT_PATH.write_text("\n".join(lines) + "\n")
    print(f"wrote {OUT_PATH} ({len(tiles)} tile bytes, {len(kinds)} actor kinds, "
          f"{len(signatures)} generated art sets, {len(virtual_ranges)} virtual ranges)")


if __name__ == "__main__":
    main()
