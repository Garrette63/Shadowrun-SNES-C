/*
 * runner_hud.c — recruited-runner HUD overlay for live play.
 *
 * Shows up to five recruited shadowrunners in a column along the right edge
 * of the game picture: a square 64x64 character portrait (decoded from the
 * cartridge ROM's LZ-compressed 4bpp graphics and 15-colour palette), with a
 * health bar, a mana bar and a white depleting stay bar underneath.
 *
 * Runner detection uses the game's own data structures:
 *   - active actor list at $7E:14CE (length word at $7E:14CC),
 *   - actor character type at $7E:1526+actor, matched against the game's
 *     13-entry character type table at ROM $80:9683 (entry 0 is Jake; 1..12
 *     are the recruitable runners),
 *   - per-character 5-byte record pointer at $7E:13C4+actor (record byte 1
 *     bit $80 marks a recruited runner, record byte 2 is current health),
 *   - per-character stat block pointer table at ROM $80:969D / bank byte at
 *     ROM $80:96B7 (byte 5 = max health, byte 1 = Magic attribute),
 *   - current mana points per character at $7E:3C96+character_index (maximum
 *     mana is Magic attribute * 10, matching the game's status screen),
 *   - Jake's equipped spell script id at $7E:3C13 and the pointer to its
 *     known-spell byte at $7E:3C1A; the marked spell-cost line uses the same
 *     cost formula the spell's script charges through command 0xAA,
 *   - the game's per-spawn-slot stay counter: actor ids at $7E:1FC4+slot,
 *     remaining stay units at $7E:2DF8+slot, and the last slot index at
 *     $7E:2DE6 (all indexed by byte offsets in steps of 2). Command 0x78
 *     ($80:A173) initialises the counter when spawning a runner:
 *         stay = base + (base >> 3) * Leadership
 *     where `base` is the runner's script-supplied constant (10..50) and
 *     Leadership is the byte at $7E:3C05 (0/1 from Skill Software). Command
 *     0xBF ($80:855E) decrements it when a scripted time block completes
 *     (it is not a per-frame/wall-clock countdown; idle and unscripted
 *     movement leave it unchanged). When it reaches 0 the follower scripts
 *     show text 0x0140 and the runner leaves.
 *   - character portrait id table at ROM $80:96D1 -> ROM $80:947A ->
 *     ROM $8D:0000 descriptor -> 3-byte compressed source pointer + palette.
 *
 * The LZ decoder mirrors the game's routine at $80:9EF0 (first literal run,
 * then alternating literal runs and absolute-offset matches with overlapping
 * forward copies), producing the same 2048-byte 64x64 4bpp portrait tiles the
 * game decompresses into $7F:5250.
 */
#include "snesrecomp/runner_hud.h"
#include "snesrecomp/bus.h"

#include <SDL.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "snes.h"

extern Snes *snesrecomp_get_snes(void);

#define SR_HUD_MAX_RUNNERS 5
#define SR_HUD_PORTRAIT_W 64
#define SR_HUD_PORTRAIT_H 64
#define SR_HUD_PORTRAIT_BYTES (SR_HUD_PORTRAIT_W * SR_HUD_PORTRAIT_H / 2)
#define SR_HUD_CHAR_COUNT 13

/* WRAM state used to find and read recruited runners. */
#define SR_WRAM_HUD_FLAG      0x1D7Du  /* nonzero while field HUD is shown */
#define SR_WRAM_HUD_MODE      0x2DE6u  /* bit 15 set => health bar hidden */
#define SR_WRAM_SPAWN_LAST    0x2DE6u  /* last spawn-slot index (step 2) */
#define SR_WRAM_SPAWN_ACTOR   0x1FC4u  /* actor id per spawn slot */
#define SR_WRAM_SPAWN_TIMER   0x2DF8u  /* remaining stay units per spawn slot */
#define SR_WRAM_LEADERSHIP    0x3C05u  /* Leadership skill byte */
#define SR_WRAM_ACTIVE_LAST   0x14CCu
#define SR_WRAM_ACTIVE_LIST   0x14CEu
#define SR_WRAM_PLAYER_ACTOR  0x0CDEu
#define SR_WRAM_ACTOR_TYPE    0x1526u
#define SR_WRAM_ACTOR_RECORD  0x13C4u
#define SR_WRAM_MANA_BASE     0x3C96u
/* Jake's own WRAM-resident 18-byte character stat block at $7E:3BFB. */
#define SR_WRAM_JAKE_BLOCK    0x3BFBu
#define SR_WRAM_JAKE_MAGIC    (SR_WRAM_JAKE_BLOCK + 1u) /* Magic attribute */
#define SR_WRAM_JAKE_MAX_HP   (SR_WRAM_JAKE_BLOCK + 5u) /* maximum health */
#define SR_WRAM_JAKE_SPELLS   (SR_WRAM_JAKE_BLOCK + 12u) /* 3C07..3C0C flags */
#define SR_WRAM_JAKE_SPELL_COUNT 6u
#define SR_WRAM_JAKE_SPELL_SCRIPT 0x3C13u /* equipped spell script id */
#define SR_WRAM_JAKE_SPELL_PTR    0x3C1Au /* pointer to equipped flag byte */

/* ROM tables (LoROM, canonical bank $80/$8D). */
#define SR_ROM_TYPE_TABLE      0x9683u
#define SR_ROM_BLOCK_PTRS      0x969Du
#define SR_ROM_BLOCK_BANKS     0x96B7u
#define SR_ROM_PORTRAIT_IDS    0x96D1u
#define SR_ROM_PORTRAIT_TABLES 0x947Au
#define SR_ROM_DESC_BANK       0x8Du

#define SR_HUD_TEXT_SCALE 1

/* --------------------------------------------------------------------- */
/* ROM access (LoROM mapping, matching the game's canonical addresses)   */
/* --------------------------------------------------------------------- */

static uint8_t sr_rom8(const uint8_t *rom, uint32_t rom_size,
                       uint8_t bank, uint16_t addr) {
    uint32_t off = ((uint32_t)(bank & 0x7Fu) << 15) | (uint32_t)(addr & 0x7FFFu);
    return (rom && off < rom_size) ? rom[off] : 0;
}

static uint16_t sr_rom16(const uint8_t *rom, uint32_t rom_size,
                         uint8_t bank, uint16_t addr) {
    return (uint16_t)(sr_rom8(rom, rom_size, bank, addr) |
                      ((uint16_t)sr_rom8(rom, rom_size, bank,
                                         (uint16_t)(addr + 1u)) << 8));
}

static uint16_t sr_wram16(const uint8_t *w, uint32_t addr) {
    return (uint16_t)(w[addr] | ((uint16_t)w[addr + 1u] << 8));
}

/* --------------------------------------------------------------------- */
/* Portrait LZ decoder (port of the game's routine at $80:9EF0)          */
/* --------------------------------------------------------------------- */

typedef struct SrHudBitReader {
    const uint8_t *data;
    uint32_t pos;      /* next 16-bit word offset inside the compressed blob */
    uint32_t end;      /* blob length */
    uint32_t cur;      /* 16-bit shift latch (byte-swapped by XBA) */
    int bits_left;     /* remaining bits in cur */
    bool fail;
} SrHudBitReader;

static int sr_hud_bit(SrHudBitReader *br) {
    if (br->bits_left == 0) {
        if (br->pos + 1u >= br->end) {
            br->fail = true;
            return 0;
        }
        uint32_t w = (uint32_t)br->data[br->pos] |
                     ((uint32_t)br->data[br->pos + 1u] << 8);
        br->pos += 2u;
        br->cur = ((w & 0xFFu) << 8) | (w >> 8); /* XBA */
        br->bits_left = 16;
    }
    int bit = (int)((br->cur >> 15) & 1u);
    br->cur = (br->cur << 1) & 0xFFFFu;
    br->bits_left--;
    return bit;
}

/* Prefix-coded count: 1 followed by MSB-first bits ending at a 1 bit. */
static int sr_hud_count(SrHudBitReader *br) {
    uint32_t a = 1;
    for (int i = 0; i < 40; i++) {
        if (sr_hud_bit(br)) return (int)a;
        a = ((a << 1) | (uint32_t)sr_hud_bit(br)) & 0xFFFFu;
    }
    br->fail = true;
    return 0;
}

/* Bit length of a small unsigned value (matches the game's $9FB6 table). */
static int sr_hud_bitlen(unsigned v) {
    int n = 0;
    while (v) {
        n++;
        v >>= 1;
    }
    return n;
}

/* Decode one 64x64 4bpp portrait into out (2048 bytes). */
static bool sr_hud_decompress(const uint8_t *rom, uint32_t rom_size,
                              uint32_t start, uint8_t *out, uint32_t out_size) {
    if (!rom || start + 4u > rom_size) return false;
    const uint8_t *d = rom + start;
    uint32_t end = rom_size - start;
    uint32_t total = (uint32_t)d[0] | ((uint32_t)d[1] << 8);
    uint32_t word1 = (uint32_t)d[2] | ((uint32_t)d[3] << 8);
    uint32_t bitpos = word1 + 2u;
    if (total == 0 || total > out_size || bitpos >= end) return false;

    SrHudBitReader br;
    memset(&br, 0, sizeof(br));
    br.data = d;
    br.pos = bitpos;
    br.end = end;

    uint32_t lit = 4u;
    uint32_t o = 0;

    /* The stream opens with a literal run (no leading control bit). */
    int n = sr_hud_count(&br);
    if (br.fail || n <= 0 || lit + (uint32_t)n > end || (uint32_t)n > total)
        return false;
    memcpy(out, d + lit, (size_t)n);
    lit += (uint32_t)n;
    o += (uint32_t)n;

    bool ctrl = false;
    while (o < total && !br.fail) {
        if (ctrl && sr_hud_bit(&br) == 0) {
            /* Control bit 0: literal run, then a mandatory match. */
            n = sr_hud_count(&br);
            if (br.fail || n <= 0 || lit + (uint32_t)n > end) return false;
            if ((uint32_t)n > total - o) n = (int)(total - o);
            memcpy(out + o, d + lit, (size_t)n);
            lit += (uint32_t)n;
            o += (uint32_t)n;
            if (o >= total) break;
        }
        /* Back-reference: distance bits sized by the current output offset. */
        int nbits = (o >> 8) ? (8 + sr_hud_bitlen((o >> 8) & 0xFFu))
                             : sr_hud_bitlen(o);
        uint32_t v = 0;
        for (int i = 0; i < nbits; i++)
            v = (v << 1) | (uint32_t)sr_hud_bit(&br);
        int len = sr_hud_count(&br) + 2;
        if (br.fail || v >= o) return false;
        for (int i = 0; i < len && o < total; i++)
            out[o++] = out[v + (uint32_t)i]; /* overlapping forward copy */
        ctrl = true;
    }
    return !br.fail && o >= total;
}

/* --------------------------------------------------------------------- */
/* Portrait graphics/palette lookup and caches                           */
/* --------------------------------------------------------------------- */

typedef struct SrHudPortraitCache {
    uint8_t tiles[SR_HUD_CHAR_COUNT][SR_HUD_PORTRAIT_BYTES];
    uint8_t palette[SR_HUD_CHAR_COUNT][15 * 2]; /* 15 BGR555 words */
    bool tiles_ok[SR_HUD_CHAR_COUNT];
    bool palette_ok[SR_HUD_CHAR_COUNT];
    bool tried[SR_HUD_CHAR_COUNT];
    SDL_Texture *textures[SR_HUD_CHAR_COUNT];
    SDL_Renderer *renderer;
} SrHudPortraitCache;

static SrHudPortraitCache s_portraits;

/* Record bytes for a character: 3-byte compressed portrait source pointer
 * followed by the portrait's 15-colour palette. */
static bool sr_hud_char_record(const uint8_t *rom, uint32_t rom_size, int idx,
                               uint8_t *bank_out, uint16_t *addr_out) {
    if (idx < 0 || idx >= SR_HUD_CHAR_COUNT) return false;
    uint16_t pid = sr_rom16(rom, rom_size, 0x80,
                            (uint16_t)(SR_ROM_PORTRAIT_IDS + idx * 2u));
    uint16_t val = sr_rom16(rom, rom_size, 0x80,
                            (uint16_t)(SR_ROM_PORTRAIT_TABLES + 2u * pid));
    if (val < 0x8000u) return false;
    uint16_t rec = sr_rom16(rom, rom_size, 0x8D, val);
    uint8_t bank = sr_rom8(rom, rom_size, 0x8D, (uint16_t)(val + 2u));
    if (!bank) return false;
    *bank_out = bank;
    *addr_out = rec;
    return true;
}

static void sr_hud_load_portrait(int idx, const uint8_t *rom,
                                 uint32_t rom_size) {
    if (idx < 0 || idx >= SR_HUD_CHAR_COUNT || s_portraits.tried[idx]) return;
    s_portraits.tried[idx] = true;
    uint8_t bank = 0;
    uint16_t rec = 0;
    if (!sr_hud_char_record(rom, rom_size, idx, &bank, &rec)) return;

    /* Palette: 15 BGR555 entries for colour indices 1..15 (index 0 is
     * transparent). */
    for (int j = 0; j < 15; j++) {
        s_portraits.palette[idx][j * 2] =
            sr_rom8(rom, rom_size, bank, (uint16_t)(rec + 3u + (uint16_t)(j * 2)));
        s_portraits.palette[idx][j * 2 + 1] =
            sr_rom8(rom, rom_size, bank,
                    (uint16_t)(rec + 4u + (uint16_t)(j * 2)));
    }
    s_portraits.palette_ok[idx] = true;

    /* Compressed source pointer at the start of the record. */
    uint16_t src = sr_rom16(rom, rom_size, bank, rec);
    uint8_t src_bank = sr_rom8(rom, rom_size, bank, (uint16_t)(rec + 2u));
    uint32_t src_off = ((uint32_t)(src_bank & 0x7Fu) << 15) |
                       (uint32_t)(src & 0x7FFFu);
    s_portraits.tiles_ok[idx] = sr_hud_decompress(
        rom, rom_size, src_off, s_portraits.tiles[idx],
        SR_HUD_PORTRAIT_BYTES);
}

static uint8_t sr_hud_expand5(unsigned v) {
    v &= 0x1Fu;
    return (uint8_t)((v << 3) | (v >> 2));
}

static SDL_Texture *sr_hud_portrait_texture(SDL_Renderer *renderer, int idx,
                                            const uint8_t *rom,
                                            uint32_t rom_size) {
    if (idx < 0 || idx >= SR_HUD_CHAR_COUNT) return NULL;
    if (s_portraits.renderer != renderer) {
        for (int i = 0; i < SR_HUD_CHAR_COUNT; i++) {
            if (s_portraits.textures[i])
                SDL_DestroyTexture(s_portraits.textures[i]);
            s_portraits.textures[i] = NULL;
        }
        s_portraits.renderer = renderer;
    }
    if (s_portraits.textures[idx]) return s_portraits.textures[idx];
    sr_hud_load_portrait(idx, rom, rom_size);
    if (!s_portraits.tiles_ok[idx] || !s_portraits.palette_ok[idx])
        return NULL;

    static uint8_t rgba[SR_HUD_PORTRAIT_W * SR_HUD_PORTRAIT_H * 4];
    const uint8_t *tiles = s_portraits.tiles[idx];
    const uint8_t *pal = s_portraits.palette[idx];
    for (int ty = 0; ty < SR_HUD_PORTRAIT_H / 8; ty++) {
        for (int tx = 0; tx < SR_HUD_PORTRAIT_W / 8; tx++) {
            int base = (ty * 8 + tx) * 32;
            for (int y = 0; y < 8; y++) {
                uint8_t p0 = tiles[base + y * 2];
                uint8_t p1 = tiles[base + y * 2 + 1];
                uint8_t p2 = tiles[base + 16 + y * 2];
                uint8_t p3 = tiles[base + 16 + y * 2 + 1];
                for (int x = 0; x < 8; x++) {
                    int b = 7 - x;
                    int c = ((p0 >> b) & 1) | (((p1 >> b) & 1) << 1) |
                            (((p2 >> b) & 1) << 2) | (((p3 >> b) & 1) << 3);
                    uint8_t *px = rgba + (((ty * 8 + y) * SR_HUD_PORTRAIT_W +
                                           (tx * 8 + x)) * 4);
                    if (c == 0) {
                        px[0] = px[1] = px[2] = 0;
                        px[3] = 0;
                    } else {
                        unsigned v = (unsigned)pal[(c - 1) * 2] |
                                     ((unsigned)pal[(c - 1) * 2 + 1] << 8);
                        px[0] = sr_hud_expand5(v);
                        px[1] = sr_hud_expand5(v >> 5);
                        px[2] = sr_hud_expand5(v >> 10);
                        px[3] = 255;
                    }
                }
            }
        }
    }
    SDL_Texture *tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                         SDL_TEXTUREACCESS_STATIC,
                                         SR_HUD_PORTRAIT_W, SR_HUD_PORTRAIT_H);
    if (!tex) return NULL;
    if (SDL_UpdateTexture(tex, NULL, rgba, SR_HUD_PORTRAIT_W * 4) != 0) {
        SDL_DestroyTexture(tex);
        return NULL;
    }
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    s_portraits.textures[idx] = tex;
    return tex;
}

void runner_hud_shutdown(void) {
    for (int i = 0; i < SR_HUD_CHAR_COUNT; i++) {
        if (s_portraits.textures[i])
            SDL_DestroyTexture(s_portraits.textures[i]);
        s_portraits.textures[i] = NULL;
    }
    s_portraits.renderer = NULL;
}

/* --------------------------------------------------------------------- */
/* Runner state gathering                                                */
/* --------------------------------------------------------------------- */

typedef struct SrHudRunner {
    int char_idx;
    uint16_t actor;
    uint16_t health;
    uint16_t max_health;
    uint16_t mana;
    uint16_t max_mana;
    uint16_t stay;
    uint16_t stay_max;
    bool has_stay;
} SrHudRunner;

/* Base stay units passed to command 0x78 by each runner's spawn script, in
 * the same order as the character type table at ROM $80:9683 (index 0 is
 * Jake; runners are indices 1..12). */
static const uint16_t s_stay_base[SR_HUD_CHAR_COUNT] = {
    0, 40, 40, 40, 30, 20, 50, 30, 40, 30, 20, 10, 10
};

/* Character type id -> character index (0 = Jake, 1..12 = runners). */
static int sr_hud_char_index(const uint8_t *rom, uint32_t rom_size,
                             uint16_t type) {
    for (int i = 1; i < SR_HUD_CHAR_COUNT; i++) {
        uint16_t t = sr_rom16(rom, rom_size, 0x80,
                              (uint16_t)(SR_ROM_TYPE_TABLE + (uint16_t)(i * 2)));
        if (t == type) return i;
    }
    return -1;
}

/* Byte `off` of a character's 18-byte stat block. */
static uint8_t sr_hud_block_byte(const uint8_t *rom, uint32_t rom_size,
                                 int idx, int off) {
    uint16_t ptr = sr_rom16(rom, rom_size, 0x80,
                            (uint16_t)(SR_ROM_BLOCK_PTRS + (uint16_t)(idx * 2)));
    uint8_t bank = sr_rom8(rom, rom_size, 0x80,
                           (uint16_t)(SR_ROM_BLOCK_BANKS + (uint16_t)(idx * 2)));
    return sr_rom8(rom, rom_size, bank, (uint16_t)(ptr + (uint16_t)off));
}

static int sr_hud_gather(const uint8_t *rom, uint32_t rom_size,
                         const uint8_t *wram, SrHudRunner *out) {
    if (!rom || !wram || !out) return 0;
    uint16_t last = sr_wram16(wram, SR_WRAM_ACTIVE_LAST);
    int count = (last & 0x8000u) ? 0 : (int)(last / 2u + 1u);
    if (count > 64) count = 64;
    uint16_t player = sr_wram16(wram, SR_WRAM_PLAYER_ACTOR);
    bool seen[SR_HUD_CHAR_COUNT];
    memset(seen, 0, sizeof(seen));
    int n = 0;
    for (int i = 0; i < count && n < SR_HUD_MAX_RUNNERS; i++) {
        uint16_t actor = sr_wram16(wram, (uint32_t)SR_WRAM_ACTIVE_LIST + (uint32_t)i * 2u);
        if (actor == player || actor >= 0x1FEu) continue;
        uint16_t type = sr_wram16(wram, (uint32_t)SR_WRAM_ACTOR_TYPE + actor);
        int ci = sr_hud_char_index(rom, rom_size, type);
        if (ci < 1 || ci >= SR_HUD_CHAR_COUNT || seen[ci]) continue;
        uint16_t rec = sr_wram16(wram, (uint32_t)SR_WRAM_ACTOR_RECORD + actor);
        if (rec == 0 || (uint32_t)rec + 4u >= 0x20000u) continue;
        /* Record byte 1 bit $80 marks a recruited runner. */
        if ((wram[rec + 1] & 0x80u) == 0) continue;
        seen[ci] = true;
        SrHudRunner *r = &out[n++];
        r->char_idx = ci;
        r->actor = actor;
        r->health = wram[rec + 2];
        r->max_health = sr_hud_block_byte(rom, rom_size, ci, 5);
        if (r->max_health == 0) r->max_health = r->health;
        unsigned magic = sr_hud_block_byte(rom, rom_size, ci, 1);
        r->max_mana = (uint16_t)(magic * 10u);
        r->mana = wram[SR_WRAM_MANA_BASE + (uint32_t)ci];
        if (r->mana > r->max_mana) r->mana = r->max_mana;

        /* The game keeps a per-spawn-slot stay counter in $7E:2DF8; its
         * initial value is base + (base >> 3) * Leadership. */
        r->has_stay = false;
        r->stay = 0;
        uint16_t slots = sr_wram16(wram, SR_WRAM_SPAWN_LAST);
        if ((slots & 0x8000u) == 0) {
            unsigned last_off = slots;
            if (last_off > 6u) last_off = 6u; /* four 16-bit queue slots */
            for (unsigned off = 0; off <= last_off; off += 2u) {
                if (sr_wram16(wram, SR_WRAM_SPAWN_ACTOR + off) == actor) {
                    r->stay = sr_wram16(wram, SR_WRAM_SPAWN_TIMER + off);
                    r->has_stay = true;
                    break;
                }
            }
        }
        uint16_t base = s_stay_base[ci];
        uint8_t leadership = wram[SR_WRAM_LEADERSHIP];
        r->stay_max = (uint16_t)(base + ((base >> 3) * leadership));
    }
    return n;
}

/* --------------------------------------------------------------------- */
/* Overlay drawing                                                       */
/* --------------------------------------------------------------------- */

static void sr_hud_draw_bar(SDL_Renderer *ren, float x, float y, float w,
                            float h, unsigned cur, unsigned max,
                            SDL_Color fill) {
    SDL_Rect bg = { (int)(x + 0.5f), (int)(y + 0.5f),
                    (int)(w + 0.5f), (int)(h + 0.5f) };
    if (bg.w < 2) bg.w = 2;
    if (bg.h < 2) bg.h = 2;
    SDL_SetRenderDrawColor(ren, 16, 22, 32, 220);
    SDL_RenderFillRect(ren, &bg);
    if (max == 0 || cur == 0) return;
    if (cur > max) cur = max;
    SDL_Rect fillr = bg;
    fillr.w = (int)((float)bg.w * (float)cur / (float)max + 0.5f);
    if (fillr.w < 1) fillr.w = 1;
    SDL_SetRenderDrawColor(ren, fill.r, fill.g, fill.b, 255);
    SDL_RenderFillRect(ren, &fillr);
}

/* Width in logical pixels (including the one-pixel outline) of the game's
 * rendered field health bar for a given maximum health. Mirrors the BG2 tile
 * layout the health-bar routine ($81AEDB) builds: (maxHP / 20) full segments,
 * a partial segment when the remainder is nonzero, plus end caps. */
static int sr_hud_player_hpbar_width(unsigned max_hp) {
    unsigned q = max_hp / 20u;
    unsigned rem = max_hp % 20u;
    int w = (int)((q + 2u) * 8u) - (rem ? 10 : 14);
    if (w < 6) w = 6;
    return w;
}

/* BG tilemap entry covering native pixel (x,y) on `layer` (mirrors ppu.c). */
static uint16_t sr_hud_bg_tile(const Ppu *p, int layer, int x, int y) {
    const BgLayer *bg = &p->bgLayer[layer];
    int px = (x + bg->hScroll) & 0x3FF;
    int py = (y + bg->vScroll) & 0x3FF;
    bool wide_tiles = bg->bigTiles || p->mode == 5 || p->mode == 6;
    int tx_bits = wide_tiles ? 4 : 3;
    int ty_bits = bg->bigTiles ? 4 : 3;
    int tx_high = wide_tiles ? 0x200 : 0x100;
    int ty_high = bg->bigTiles ? 0x200 : 0x100;
    uint16_t adr = (uint16_t)(bg->tilemapAdr +
        ((((py >> ty_bits) & 0x1F) << 5) | ((px >> tx_bits) & 0x1F)));
    if ((px & tx_high) && bg->tilemapWider) adr += 0x400;
    if ((py & ty_high) && bg->tilemapHigher)
        adr += bg->tilemapWider ? 0x800 : 0x400;
    return p->vram[adr & 0x7FFF];
}

/* Same visibility test as ppu.c: the health bar's fixed right-cap tiles at
 * native tile column 30, rows 1..3 are replaced when a dialogue or menu window
 * is drawn over the HUD, which means the health bar is hidden on screen. */
static bool sr_hud_player_bar_present(const Snes *sn) {
    if (!sn || !sn->ppu) return true;
    const Ppu *p = sn->ppu;
    if (!p->layer[2].mainScreenEnabled) return false;
    return sr_hud_bg_tile(p, 2, 30 * 8, 1 * 8) == 0x6C04u &&
           sr_hud_bg_tile(p, 2, 30 * 8, 2 * 8) == 0x6C07u &&
           sr_hud_bg_tile(p, 2, 30 * 8, 3 * 8) == 0xEC04u;
}

/* Mana cost of Jake's equipped spell. The status-screen Magic submenu stores
 * the chosen spell's handler script id at $7E:3C13 and a pointer to the
 * corresponding known-spell byte (in $7E:3BFB block bytes 12..17) at
 * $7E:3C1A. When cast, command 0x93 ($80:8EDA) spawns that script with the
 * known-spell byte as its argument, and the script pays for the cast through
 * command 0xAA ($80:8B43). The six scripts charge:
 *   $02C9 Powerball, $01F3 Heal, $0062 Invisibility, $01E2 Armor,
 *   $0022 Freeze: 4 + spell byte
 *   $01EC Summon Spirit: 8 + (spell byte << 1)
 * Normal spell flags are 1; the byte value is still used as the level so a
 * modified save matches what the script will actually deduct. */
static unsigned sr_hud_jake_spell_cost(const uint8_t *wram) {
    uint16_t script = sr_wram16(wram, SR_WRAM_JAKE_SPELL_SCRIPT);
    if (script == 0) return 0;
    uint16_t ptr = sr_wram16(wram, SR_WRAM_JAKE_SPELL_PTR);
    if (ptr < SR_WRAM_JAKE_SPELLS ||
        ptr >= SR_WRAM_JAKE_SPELLS + SR_WRAM_JAKE_SPELL_COUNT)
        return 0;
    unsigned level = wram[ptr];
    if (level == 0) return 0;
    switch (script) {
    case 0x02C9u: /* Powerball */
    case 0x01F3u: /* Heal */
    case 0x0062u: /* Invisibility */
    case 0x01E2u: /* Armor */
    case 0x0022u: /* Freeze */
        return 4u + level;
    case 0x01ECu: /* Summon Spirit */
        return 8u + (level << 1);
    default:
        return 0;
    }
}

/* Player mana bar: same black interior and grey outline as the health bar,
 * half its thickness, with a blue fill instead of red. A bright vertical
 * marker shows where the fill will end after paying `cost` mana (clamped to
 * the interior when current mana is below the cost). */
static void sr_hud_draw_player_mana(SDL_Renderer *ren, float x, float y,
                                    float w, float h, float border_x,
                                    float border_y, unsigned cur,
                                    unsigned max, unsigned cost,
                                    SDL_Color fill) {
    SDL_Rect box = { (int)(x + 0.5f), (int)(y + 0.5f),
                     (int)(w + 0.5f), (int)(h + 0.5f) };
    if (box.w < 3 || box.h < 3) return;
    int bx = (int)(border_x + 0.5f);
    int by = (int)(border_y + 0.5f);
    if (bx < 1) bx = 1;
    if (by < 1) by = 1;
    SDL_Rect inner = { box.x + bx, box.y + by, box.w - 2 * bx,
                       box.h - 2 * by };
    if (inner.w < 1 || inner.h < 1) return;

    SDL_SetRenderDrawColor(ren, 132, 132, 132, 255);
    SDL_RenderFillRect(ren, &box);
    SDL_SetRenderDrawColor(ren, 0, 0, 0, 255);
    SDL_RenderFillRect(ren, &inner);
    if (max == 0) return;
    if (cur > max) cur = max;
    if (cur > 0) {
        SDL_Rect fillr = inner;
        fillr.w = (int)((float)inner.w * (float)cur / (float)max + 0.5f);
        if (fillr.w < 1) fillr.w = 1;
        SDL_SetRenderDrawColor(ren, fill.r, fill.g, fill.b, 255);
        SDL_RenderFillRect(ren, &fillr);
    }
    if (cost > 0) {
        unsigned after = (cur > cost) ? (cur - cost) : 0u;
        int mw = bx;
        if (mw > inner.w) mw = inner.w;
        int mx = inner.x +
            (int)((float)inner.w * (float)after / (float)max + 0.5f);
        if (mx < inner.x) mx = inner.x;
        if (mx > inner.x + inner.w - mw) mx = inner.x + inner.w - mw;
        SDL_Rect marker = { mx, inner.y, mw, inner.h };
        SDL_SetRenderDrawColor(ren, 255, 245, 190, 255);
        SDL_RenderFillRect(ren, &marker);
    }
}

void runner_hud_draw(SDL_Renderer *renderer, const SDL_Rect *game_dst,
                     int view_w, int view_h) {
    if (!renderer || !game_dst || game_dst->w <= 0 || game_dst->h <= 0)
        return;
    if (view_w <= 0 || view_h <= 0) return;
    uint32_t rom_size = 0;
    const uint8_t *rom = bus_get_rom(&rom_size);
    const uint8_t *wram = bus_get_wram();
    if (!rom || !wram) return;

    /* Hide the extra HUD (player mana bar and runner panels) whenever the
     * game's health bar is hidden, using the same test as the game's HUD
     * routine ($81AEDB): skip when $7E:1D7D (16-bit) is zero or bit 15 of
     * $7E:2DE6 is set (dialogue windows, transitions). Also skip while a
     * full-screen game panel is open ($7E:1F7E/$7E:1F7F, e.g. the status
     * menu), while the display is forced blank or mid-fade (brightness < 15
     * covers the whole screen fade during transitions), and in Wide View
     * whenever the field map is not valid or a Wide View UI panel is covering
     * the screen. This keeps the overlay off-screen during centered/menu/UI
     * transitions as well as the black transition frames. */
    Snes *sn = snesrecomp_get_snes();
    {
        uint16_t hud_flag = (uint16_t)(wram[SR_WRAM_HUD_FLAG] |
                                       ((uint16_t)wram[SR_WRAM_HUD_FLAG + 1u] << 8));
        uint16_t mode_flag = (uint16_t)(wram[SR_WRAM_HUD_MODE] |
                                        ((uint16_t)wram[SR_WRAM_HUD_MODE + 1u] << 8));
        if (hud_flag == 0 || (mode_flag & 0x8000u) != 0) return;
        if (wram[0x1F7E] != 0 || wram[0x1F7F] != 0) return;
        if (!sr_hud_player_bar_present(sn)) return;
        if (sn && sn->ppu) {
            const Ppu *p = sn->ppu;
            if (p->forcedBlank || p->brightness < 15) return;
            if (p->wideEnabled && (!p->wideWorldMapValid || p->wideMenuUI))
                return;
        }
    }

    SrHudRunner runners[SR_HUD_MAX_RUNNERS];
    int n = sr_hud_gather(rom, rom_size, wram, runners);

    /* Player mana bar state: shown beneath the health bar only when Jake has
     * at least one point of Magic. Mana pools are Magic x 10 (status screen). */
    unsigned jake_magic = wram[SR_WRAM_JAKE_MAGIC];
    bool show_player_mana = jake_magic >= 1u;
    unsigned jake_maxhp = wram[SR_WRAM_JAKE_MAX_HP];
    unsigned jake_maxmana = jake_magic * 10u;
    unsigned jake_mana = wram[SR_WRAM_MANA_BASE]; /* Jake is character index 0 */
    if (jake_mana > jake_maxmana) jake_mana = jake_maxmana;
    unsigned jake_spell_cost = sr_hud_jake_spell_cost(wram);

    if (n == 0 && !show_player_mana) return;

    /* Scale logical SNES pixels to window pixels. Element sizes use the
     * smaller axis so the portraits stay square on screen. */
    float sx = (float)game_dst->w / (float)view_w;
    float sy = (float)game_dst->h / (float)view_h;
    float u = (sx < sy) ? sx : sy;
    if (u < 0.5f) u = 0.5f;

    /* Runner/companion HUD portrait only (the game's dialogue portraits are
     * untouched): 20% smaller than the previous 18x18 layout. */
    float port = 14.4f * u;
    float inner_pad = 1.4f * u;
    if (inner_pad < 2.0f) inner_pad = 2.0f;
    float gap = 1.0f * u;
    if (gap < 1.0f) gap = 1.0f;
    float bar_h = 1.4f * u;
    if (bar_h < 2.0f) bar_h = 2.0f;
    float slot_h = port + gap + bar_h + gap + bar_h + gap + bar_h;
    float slot_gap = 2.8f * u;
    if (slot_gap < 1.0f) slot_gap = 1.0f;

    /* The player's health bar is a black box with a one-logical-pixel grey
     * outline at the top-right of the centered native viewport. Match its
     * box outline, thickness and colour. */
    int outline_t = (int)(u + 0.5f);
    if (outline_t < 1) outline_t = 1;
    float border = (float)outline_t;
    float panel_w = port + 2.0f * (border + inner_pad);
    float panel_h = slot_h + 2.0f * (border + inner_pad);

    /* Align the column with the player's health bar. In Wide View the field
     * PPU patch moves the native health bar to a compact top-right placement
     * (visible bar 5 px from the right edge, top at logical y 5, bottom edge
     * at y 15); in native mode and on centered menu/transition screens the bar
     * stays at its original native position (right edge 241, bottom y 24). */
    bool wideFieldHud = false;
    if (sn && sn->ppu && sn->ppu->wideEnabled && sn->ppu->wideWorldMapValid &&
        !sn->ppu->wideMenuUI)
        wideFieldHud = true;
    float bar_right_l;
    float hp_bottom_l;
    if (wideFieldHud) {
        bar_right_l = (float)view_w - 5.0f; /* compact right margin */
        hp_bottom_l = 15.0f;                /* shifted up 9 px */
    } else if (view_w > 256) {
        bar_right_l = (float)((view_w - 256) / 2 + 241); /* centered bar */
        hp_bottom_l = 24.0f;
    } else {
        bar_right_l = (float)view_w - 15.0f; /* native right edge */
        hp_bottom_l = 24.0f;
    }
    /* Player mana bar goes directly beneath the health bar, at half its
     * thickness. Runners stack below it when it is visible, otherwise they
     * start directly under the health bar. */
    float mana_top_l = hp_bottom_l + 2.0f;
    const float mana_h_l = 5.0f; /* half of the 10-px health bar */
    float first_top_l = show_player_mana ? (mana_top_l + mana_h_l + 2.0f)
                                         : (hp_bottom_l + 2.0f);
    float panel_x = (float)game_dst->x + bar_right_l * sx - panel_w;
    float panel_y0 = (float)game_dst->y + first_top_l * sy;

    SDL_BlendMode old_blend = SDL_BLENDMODE_NONE;
    SDL_GetRenderDrawBlendMode(renderer, &old_blend);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    if (show_player_mana) {
        int hp_w_l = sr_hud_player_hpbar_width(jake_maxhp);
        float mx = (float)game_dst->x + (bar_right_l - (float)hp_w_l) * sx;
        float my = (float)game_dst->y + mana_top_l * sy;
        SDL_Color mana_col = { 72, 148, 255, 255 };
        sr_hud_draw_player_mana(renderer, mx, my, (float)hp_w_l * sx,
                                mana_h_l * sy, sx, sy, jake_mana, jake_maxmana,
                                jake_spell_cost, mana_col);
    }

    for (int i = 0; i < n; i++) {
        SrHudRunner *r = &runners[i];
        float ptop = panel_y0 + (float)i * (panel_h + slot_gap);
        float cx = panel_x + border + inner_pad;
        float cy = ptop + border + inner_pad;

        /* Same box outline as the player's health bar: black interior with a
         * one-logical-pixel grey (132,132,132) border. */
        SDL_Rect panel = { (int)(panel_x + 0.5f), (int)(ptop + 0.5f),
                           (int)(panel_w + 0.5f), (int)(panel_h + 0.5f) };
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderFillRect(renderer, &panel);
        SDL_Rect o_top = { panel.x, panel.y, panel.w, outline_t };
        SDL_Rect o_bot = { panel.x, panel.y + panel.h - outline_t,
                           panel.w, outline_t };
        SDL_Rect o_left = { panel.x, panel.y, outline_t, panel.h };
        SDL_Rect o_right = { panel.x + panel.w - outline_t, panel.y,
                             outline_t, panel.h };
        SDL_SetRenderDrawColor(renderer, 132, 132, 132, 255);
        SDL_RenderFillRect(renderer, &o_top);
        SDL_RenderFillRect(renderer, &o_bot);
        SDL_RenderFillRect(renderer, &o_left);
        SDL_RenderFillRect(renderer, &o_right);

        /* Portrait. */
        SDL_Texture *tex = sr_hud_portrait_texture(renderer, r->char_idx, rom,
                                                   rom_size);
        if (tex) {
            SDL_Rect pr = { (int)(cx + 0.5f), (int)(cy + 0.5f),
                            (int)(port + 0.5f), (int)(port + 0.5f) };
            if (pr.w < 8) pr.w = 8;
            if (pr.h < 8) pr.h = 8;
            SDL_RenderCopy(renderer, tex, NULL, &pr);
        }

        float by = cy + port + gap;
        SDL_Color hp_col = { 232, 76, 76, 255 };
        SDL_Color mp_col = { 72, 148, 255, 255 };
        sr_hud_draw_bar(renderer, cx, by, port, bar_h, r->health,
                        r->max_health, hp_col);
        by += bar_h + gap;
        sr_hud_draw_bar(renderer, cx, by, port, bar_h, r->mana, r->max_mana,
                        mp_col);
        by += bar_h + gap;

        /* Remaining stay counter as a depleting white bar. The game's value
         * is the event-driven timer at $7E:2DF8; stay_max mirrors the spawn
         * formula. */
        SDL_Color stay_col = { 255, 255, 255, 255 };
        if (r->has_stay && r->stay_max)
            sr_hud_draw_bar(renderer, cx, by, port, bar_h, r->stay,
                            r->stay_max, stay_col);
        else
            sr_hud_draw_bar(renderer, cx, by, port, bar_h, 0, 1, stay_col);
    }

    SDL_SetRenderDrawBlendMode(renderer, old_blend);
}
