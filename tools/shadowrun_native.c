/* Shadowrun-native reset/NMI glue for the CPU-free frame driver. */
#include <snesrecomp/snesrecomp.h>
#include <snesrecomp/platform.h>
#include <snesrecomp/func_table.h>
#include <snesrecomp/bus.h>
#include <snesrecomp/cpu_ops.h>
#include "snes.h"
#include "shadowrun_corpse_art.h"
#include "shadowrun_enemy_corpse_art.h"
#include <stdlib.h>
#include <string.h>

extern Snes *snesrecomp_get_snes(void);
extern void gen_8088EB(void) __attribute__((weak));
extern void gen_808A43(void);
static uint16_t sr_wram_rd16(const uint8_t *w, uint32_t off);

/* Gunshot sound pending markers (Options -> Enhanced Sound).
 *
 * The attack setup routine at $80:8860 reads the firing runner's equipped
 * weapon damage into DP $A5 and calls the shared SFX helper $80:88EB with the
 * weapon-class sound offset (0x0C heavy, 0x40 automatic, 0x0E light/pistol).
 * Wrap that helper to record the requested mapped SPC SFX entry, the actual
 * weapon damage, and the firing weapon's item kind (from the runner equipment
 * row); the platform sound layer consumes the marker on the matching SPC
 * command and applies a damage/weapon-specific pitch/volume profile. */
#define SR_GUN_SOUND_WINDOW        16u
#define SR_GUN_SOUND_QUEUE_MAX     8u
#define SR_GUN_SOUND_SFX_HEAVY     0x06u
#define SR_GUN_SOUND_SFX_AUTO      0x24u
#define SR_GUN_SOUND_SFX_LIGHT     0x07u

typedef struct {
    uint8_t sfx_id;
    uint8_t damage;
    uint16_t weapon_kind;
    uint32_t frame;
} SrGunSoundPending;

static SrGunSoundPending s_gun_sound_pending[SR_GUN_SOUND_QUEUE_MAX];
static uint8_t s_gun_sound_pending_count = 0;

static void sr_gun_sound_prune(uint32_t frame) {
    uint8_t keep = 0;
    for (uint8_t i = 0; i < s_gun_sound_pending_count; i++) {
        if (frame <= s_gun_sound_pending[i].frame + SR_GUN_SOUND_WINDOW) {
            if (keep != i) s_gun_sound_pending[keep] = s_gun_sound_pending[i];
            keep++;
        }
    }
    s_gun_sound_pending_count = keep;
}

/* Map the sound-table byte offset passed to $80:88EB (the script sound index
 * doubled by the caller) to the stock SPC SFX entry at $80:C483. */
static uint8_t sr_gun_sound_sfx_for_offset(uint16_t sound_offset) {
    switch (sound_offset & 0x00FFu) {
        case 0x0Cu: return SR_GUN_SOUND_SFX_HEAVY;  /* class 0 */
        case 0x40u: return SR_GUN_SOUND_SFX_AUTO;   /* class 1 */
        case 0x0Eu: return SR_GUN_SOUND_SFX_LIGHT;  /* class 6 */
        default: return 0u;
    }
}

/* Resolve the firing runner's equipped weapon item kind from the same actor-kind
 * -> runner-row table that $80:8860 uses: $80:9683 maps actor kind to a runner
 * index (X * 4 = equipment row offset from $7E:3C2E), the weapon item actor
 * type is at row offset 3 ($7E:3C31 + X*4), and $8D:B031[type] holds its item
 * kind at entry offset 3.  This distinguishes same-damage pistols (Beretta vs
 * Zip-Gun vs Colt) and the Uzi from other automatic-mode weapons. */
static uint16_t sr_gun_weapon_kind_for_actor(uint16_t actor_slot) {
    uint8_t *w = bus_get_wram();
    Snes *sn = snesrecomp_get_snes();
    if (!w || !sn || !sn->cart || !sn->cart->rom) return 0u;
    if (actor_slot >= 0x58u) return 0u;
    const uint8_t *rom = sn->cart->rom;
    uint32_t rom_size = sn->cart->romSize;
    uint16_t actor_kind = sr_wram_rd16(w, 0x1526u + actor_slot);
    for (uint16_t x = 0; x < 0x1Au; x += 2u) {
        if (0x1683u + x + 1u >= rom_size) break;
        uint16_t table_kind = (uint16_t)(rom[0x1683u + x] |
                                         ((uint16_t)rom[0x1683u + x + 1u] << 8));
        if (table_kind != actor_kind) continue;
        uint16_t weapon_type = sr_wram_rd16(w, 0x3C31u + (uint32_t)x * 4u);
        if (weapon_type == 0xFFFFu) return 0u;
        uint32_t kind_off = 0x6B031u + (uint32_t)weapon_type + 3u;
        if (kind_off + 2u > rom_size) return 0u;
        return (uint16_t)(rom[kind_off] |
                          ((uint16_t)rom[kind_off + 1u] << 8));
    }
    return 0u;
}

static void sr_gun_sound_mark(uint16_t sound_offset, uint8_t damage, uint16_t weapon_kind) {
    uint8_t sfx_id = sr_gun_sound_sfx_for_offset(sound_offset);
    if (sfx_id == 0u) return;
    Snes *sn = snesrecomp_get_snes();
    uint32_t frame = sn ? sn->frames : 0u;
    sr_gun_sound_prune(frame);
    if (s_gun_sound_pending_count >= SR_GUN_SOUND_QUEUE_MAX) return;
    SrGunSoundPending *entry =
        &s_gun_sound_pending[s_gun_sound_pending_count++];
    entry->sfx_id = sfx_id;
    entry->damage = damage;
    entry->weapon_kind = weapon_kind;
    entry->frame = frame;
}

/* Consume the oldest pending gunshot marker matching the delivered SPC SFX
 * entry.  The platform receives the firing weapon's stock damage byte and item
 * kind, then applies that shot's profile. */
bool sr_gun_sound_take(uint8_t sfx_id, uint8_t *damage_out,
                       uint16_t *weapon_kind_out) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn) return false;
    sr_gun_sound_prune(sn->frames);
    for (uint8_t i = 0; i < s_gun_sound_pending_count; i++) {
        if (s_gun_sound_pending[i].sfx_id != sfx_id) continue;
        if (damage_out) *damage_out = s_gun_sound_pending[i].damage;
        if (weapon_kind_out) *weapon_kind_out = s_gun_sound_pending[i].weapon_kind;
        for (uint8_t j = (uint8_t)(i + 1u); j < s_gun_sound_pending_count; j++)
            s_gun_sound_pending[j - 1] = s_gun_sound_pending[j];
        s_gun_sound_pending_count--;
        return true;
    }
    return false;
}

/* $80:88EB wrapper: A = weapon-class sound-table offset, DP $A5 = the firing
 * runner's weapon damage.  Record the marker before the original routine sends
 * its SPC commands; the original executes with unchanged timing/state. */
static void sr_gun_sound_wrapper(void) {
    uint8_t *w = bus_get_wram();
    uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
    uint8_t damage = 0;
    if (w) damage = w[(uint32_t)((dp + 0x00A5u) & 0xFFFFu) & 0x1FFFFu];
    uint16_t sound_offset = (uint16_t)(g_cpu.C & 0xFFFFu);
    uint16_t actor_slot = (uint16_t)(g_cpu.Y & 0xFFFFu);
    uint16_t weapon_kind = sr_gun_weapon_kind_for_actor(actor_slot);
    sr_gun_sound_mark(sound_offset, damage, weapon_kind);
    if (gen_8088EB) gen_8088EB();
}

/* Enemy death sound pending markers (Options -> Enhanced Sound).
 *
 * Every standard enemy death plays the same scripted SPC death effect, so
 * the sound layer cannot tell enemy species apart from the SFX command alone.
 * When an Orc or Troll corpse object spawns, record a pending death effect
 * tagged with its sound profile; the platform sound layer consumes it on the
 * next matching SPC script-SFX command and temporarily makes that single
 * playthrough louder and/or deeper. */
#define SR_DEATH_SOUND_WINDOW       12u
#define SR_DEATH_SOUND_QUEUE_MAX    4u
#define SR_DEATH_SOUND_ORC          1u
#define SR_DEATH_SOUND_TROLL        2u
#define SR_TROLL_ENEMY_KIND         0x0058u

typedef struct {
    uint8_t profile;
    uint32_t frame;
} SrDeathSoundPending;

static SrDeathSoundPending s_death_sound_pending[SR_DEATH_SOUND_QUEUE_MAX];
static uint8_t s_death_sound_pending_count = 0;

static void sr_death_sound_prune(uint32_t frame) {
    uint8_t keep = 0;
    for (uint8_t i = 0; i < s_death_sound_pending_count; i++) {
        if (frame <= s_death_sound_pending[i].frame + SR_DEATH_SOUND_WINDOW) {
            if (keep != i) s_death_sound_pending[keep] = s_death_sound_pending[i];
            keep++;
        }
    }
    s_death_sound_pending_count = keep;
}

static void sr_death_sound_mark(uint8_t profile) {
    Snes *sn = snesrecomp_get_snes();
    uint32_t frame = sn ? sn->frames : 0u;
    sr_death_sound_prune(frame);
    if (s_death_sound_pending_count >= SR_DEATH_SOUND_QUEUE_MAX) return;
    SrDeathSoundPending *entry =
        &s_death_sound_pending[s_death_sound_pending_count++];
    entry->profile = profile;
    entry->frame = frame;
}

/* Consume the oldest pending enemy death effect; returns 0 for none, or one
 * of the SR_DEATH_SOUND_* profiles.  Called by the platform when the mapped
 * enemy-death SPC effect command is delivered. */
uint8_t sr_enemy_death_sound_take(void) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn) return 0u;
    sr_death_sound_prune(sn->frames);
    if (s_death_sound_pending_count == 0u) return 0u;
    uint8_t profile = s_death_sound_pending[0].profile;
    for (uint8_t i = 1; i < s_death_sound_pending_count; i++)
        s_death_sound_pending[i - 1] = s_death_sound_pending[i];
    s_death_sound_pending_count--;
    return profile;
}

/* In-game title/main menu fallback state.  The title front-end runs from the
 * NMI renderer routine $81E66F every frame while its menu is up; $81F267 is
 * dispatched by the boot flow immediately after the title routine returns
 * (after New Game / Saved Game / etc.), so that clears the fallback before the
 * next frame's input update.  A short frame window also prevents any stale
 * flag after loading a non-title state. */
static bool s_title_fallback_seen = false;
static uint32_t s_title_fallback_frame = 0;

/* Set on a fresh boot only (not when restoring a save state) and cleared as
 * soon as the title front-end or a field gameplay frame appears.  While true,
 * the live input filter lets Enter/mouse clicks send Start to skip the initial
 * company/intro screens and opening cinematic. */
static bool s_startup_intro_skip = false;
/* The game's modal menu loop ($80A654/$80A632) waits on NMI via $81B05D with
 * return PC $80A67A every frame it is accepting input.  Track that loop so the
 * live mouse layer can keep modal menus (status item list, item context menu,
 * field context menus/dialogue choices) in menu mode even when stale cursor
 * variables or a paused field script would otherwise look like field play. */
static bool s_game_menu_seen = false;
static uint32_t s_game_menu_frame = 0;

bool sr_game_menu_loop_active(void) {
    if (!s_game_menu_seen) return false;
    Snes *sn = snesrecomp_get_snes();
    if (!sn) return false;
    return (uint32_t)(sn->frames - s_game_menu_frame) <= 2u;
}
/* The company/copyright screens are a fixed boot routine ($81E77D) whose
 * long frame-wait loops ignore the controller entirely.  When a live skip
 * request arrives while that routine is running, its wait calls are completed
 * immediately so the boot flow reaches the intro/title without the fixed
 * 150+180-frame delays. */
static bool s_in_company_screen = false;
static bool s_company_skip_requested = false;

bool sr_startup_intro_skip_active(void) {
    return s_startup_intro_skip;
}

void sr_startup_request_skip(void) {
    if (s_startup_intro_skip) s_company_skip_requested = true;
}

bool sr_title_menu_fallback_active(void) {
    if (!s_title_fallback_seen) return false;
    Snes *sn = snesrecomp_get_snes();
    if (!sn) return false;
    return (uint32_t)(sn->frames - s_title_fallback_frame) <= 2u;
}

extern void gen_00E34C(void);
extern void gen_00C0E2(void);
extern void gen_80A0B6(void);
extern void gen_80A0DF(void);
extern void gen_80A0EB(void);
extern void gen_80A113(void);
extern void gen_81E77D(void);
extern void gen_81F1EA(void);
extern void gen_81D651(void);
extern void gen_80960B(void);
extern void gen_80A7C2(void);
extern void gen_80D12C(void);

/* ------------------------------------------------------------------------
 * Fast UI/VRAM uploads.
 *
 * The game's menu/text renderer fills VRAM through the NMI handler's
 * $81A99D transfer queue: main-thread code sets one of the WRAM flags
 * $0212/$0214/$0216/$0218 and then spins in one of the tiny wait routines
 * $81AC6B/79/7F/85 until VBlank NMI services it.  Opening the character /
 * status screen issues dozens of these transfers and reveal steps, so the
 * unmodified game takes about 1.5-1.7 seconds to bring the screen up.
 *
 * In live play we perform those same transfers directly from the wait-routine
 * dispatch in func_table.c, allowing the main thread to continue in the same
 * frame.  The uploader is intentionally bypassed in headless/scripted
 * verification runs so deterministic frame baselines stay unchanged
 * (SMK_FAST_UI=1/0 forces it for testing).
 * --------------------------------------------------------------------- */

static bool sr_live_timing_enabled(void) {
    return !platform_is_headless() &&
           !getenv("SNESRECOMP_PAD_SCRIPT") &&
           !getenv("SMK_SCRIPT");
}

static bool sr_fast_ui_enabled(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *ev = getenv("SMK_FAST_UI");
        if (ev && *ev) mode = atoi(ev) != 0;
        else mode = sr_live_timing_enabled();
    }
    return mode != 0;
}

/* Full-speed live play. Some busy scenes (e.g. the crowded Anders building
 * gunfight in save slot 10) need slightly more than one 357k-cycle NTSC frame
 * of main-loop work; the game's NMI-synced main loop then misses a frame and
 * drops to 30 Hz, exactly as on real hardware. Live play runs the recompiled
 * CPU at 2x clock while the PPU/NMI/APU frame clock stays native, so those
 * frames complete in time and the game keeps its intended 60 Hz update rate.
 * Headless/scripted verification runs keep cycle-exact CPU timing so the
 * framebuffer baselines are unchanged; SMK_FULL_SPEED=1/0 forces it on/off. */
static bool sr_full_speed_enabled(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *ev = getenv("SMK_FULL_SPEED");
        if (ev && *ev) mode = atoi(ev) != 0;
        else mode = sr_live_timing_enabled();
    }
    return mode != 0;
}

static uint16_t sr_wram_rd16(const uint8_t *w, uint32_t off) {
    return (uint16_t)(w[off] | ((uint16_t)w[off + 1] << 8));
}

/* $81B19F is a small DMA-queue drain routine used by the game's text/OAM
 * uploader.  It cannot be lifted directly because the original sets S to a
 * private argument area at $1159.  Model the same queue here: $115A holds
 * back-to-back 8-byte descriptors, each
 *   size, VMAIN byte, source bank byte, source address, VRAM destination
 * terminated by a zero size.  $1766 is the "queue has entries" flag and
 * $1764 is the write cursor.
 *
 * Transfer the bytes directly to the PPU data port instead of leaving a DMA
 * request for the next CPU cycle.  This keeps multiple queued descriptors in
 * order and matches the work performed by the original routine. */
static void sr_81b19f_wrapper(void) {
    uint8_t *w = bus_get_wram();
    if (!w || sr_wram_rd16(w, 0x1766) == 0) return;

    uint32_t off = 0x115A;
    for (int guard = 0; guard < 256; guard++) {
        uint16_t size = sr_wram_rd16(w, off);
        if (size == 0) break;
        uint8_t vmain = w[off + 2];
        uint8_t bank = w[off + 3];
        uint16_t src = sr_wram_rd16(w, off + 4);
        uint16_t dst = sr_wram_rd16(w, off + 6);

        bus_write8(0, 0x2115, vmain);
        bus_write8(0, 0x2116, (uint8_t)(dst & 0xFF));
        bus_write8(0, 0x2117, (uint8_t)(dst >> 8));
        for (uint16_t i = 0; i < size; i++) {
            uint8_t byte = bus_read8(bank, (uint16_t)(src + i));
            bus_write8(0, (i & 1) ? 0x2119 : 0x2118, byte);
        }
        off += 8;
    }

    w[0x1764] = 0;
    w[0x1765] = 0;
    w[0x1766] = 0;
    w[0x1767] = 0;
    bus_write8(0, 0x420B, 0);
}

/* The script/text renderer dispatches four tiny command handlers through the
 * indirect jump table at $B32D.  Their targets are not reachable to the
 * static call-graph lift, and the bank-$81 copies are not aliases the native
 * table knows about.  Implement the four handlers directly; they only touch
 * the text cursor/scroll state and return carry to tell the renderer whether
 * to continue processing the string. */
static void sr_81b33b_wrapper(void) {
    op_xba();
    op_asl_a16();
    OP_SEC();
    op_sbc_imm16(0x0400);
    bus_write16(g_cpu.DB, 0x1362, CPU_A16());
    OP_CLC();
}

static void sr_81b346_wrapper(void) {
    OP_CLC();
    op_lda_abs16(0x136C);
    op_adc_imm16(0x0020);
    op_and_imm16(0x03E0);
    op_ora_imm16(0x0802);
    bus_write16(g_cpu.DB, 0x136C, CPU_A16());

    uint16_t line = (uint16_t)(bus_read16(g_cpu.DB, 0x1366) + 1);
    bus_write16(g_cpu.DB, 0x1366, line);
    cpu_update_nz16(line);
    op_lda_abs16(0x1366);
    uint16_t limit = bus_read16(g_cpu.DB, 0x1368);
    /* CMP $1368: carry clear when A < limit, which skips the wrap block. */
    uint16_t cmp = (uint16_t)(CPU_A16() - limit);
    g_cpu.flag_C = CPU_A16() >= limit;
    g_cpu.flag_Z = (cmp == 0);
    g_cpu.flag_N = (cmp & 0x8000) != 0;
    if (g_cpu.flag_C) {
        op_lda_abs16(0x1368);
        bus_write16(g_cpu.DB, 0x1366, CPU_A16());
        OP_CLC();
        op_lda_abs16(0x136A);
        op_adc_imm16(0x0008);
        bus_write16(g_cpu.DB, 0x136A, CPU_A16());
    }
    op_lda_imm16(0x0003);
    bus_write16(g_cpu.DB, 0x1370, CPU_A16());
    OP_SEC();
}

static void sr_81b379_wrapper(void) {
    uint16_t ptr = bus_wram_read16(g_cpu.DP + 0x34);
    op_lda_abs16(ptr);
    op_inc_dp16(0x34);
    op_and_imm16(0x00FF);
    bus_write16(g_cpu.DB, 0x1370, CPU_A16());
    OP_SEC();
}

static void sr_81b385_wrapper(void) {
    uint16_t v = (uint16_t)(bus_read16(g_cpu.DB, 0x136C) - 1);
    bus_write16(g_cpu.DB, 0x136C, v);
    cpu_update_nz16(v);
    op_lda_imm16(0x0001);
    bus_write16(g_cpu.DB, 0x1370, CPU_A16());
    OP_SEC();
}

static void sr_wram_wr16(uint8_t *w, uint32_t off, uint16_t v) {
    w[off] = (uint8_t)(v & 0xff);
    w[off + 1] = (uint8_t)(v >> 8);
}

static void sr_vram_copy_from_wram(uint16_t vram_addr, const uint8_t *src,
                                   int bytes) {
    for (int i = 0; i + 1 < bytes; i += 2) {
        uint16_t word = (uint16_t)(src[i] | ((uint16_t)src[i + 1] << 8));
        snesrecomp_write_vram((uint16_t)(vram_addr + i / 2), word);
    }
}

bool sr_native_ui_fast_call(uint32_t snes_addr) {
    /* Track the company/copyright boot screen and its fast-skip window. */
    if (snes_addr == 0x81E77Du) {
        s_in_company_screen = true;
    } else if (snes_addr == 0x80A113u) {
        /* The boot screen routine has returned and the title/intro chooser is
         * starting; stop company fast-skipping. */
        s_in_company_screen = false;
        s_company_skip_requested = false;
    }
    if (s_in_company_screen && s_company_skip_requested &&
        (snes_addr == 0x81EE7Cu || snes_addr == 0x81EE96u)) {
        if (snes_addr == 0x81EE96u) g_cpu.X = 0;
        return true;
    }

    /* Track the in-game title/main menu so live Arrow keys + Enter always work
     * there as a fallback (see sr_input_override in shadowrun_mouse.c). */
    if (snes_addr == 0x81E66Fu) {
        Snes *sn = snesrecomp_get_snes();
        s_startup_intro_skip = false;
        s_in_company_screen = false;
        s_company_skip_requested = false;
        s_title_fallback_seen = true;
        if (sn) s_title_fallback_frame = sn->frames;
    } else if (snes_addr == 0x81F267u) {
        s_title_fallback_seen = false;
    } else if (snes_addr == 0x80DFDEu) {
        s_startup_intro_skip = false;
        s_in_company_screen = false;
        s_company_skip_requested = false;
    }
    if (snes_addr == 0x81B05Du) {
        uint32_t ret = recomp_native_current_return_pc();
        if (ret == 0x80A67Au) {
            Snes *sn = snesrecomp_get_snes();
            s_game_menu_seen = true;
            if (sn) s_game_menu_frame = sn->frames;
        }
        /* $81B05D latches the frame counter and returns on the next NMI.
         * The status-screen reveal loop at $80E43A calls it once per window
         * step; the scripted-dialogue setup at $80940C pauses 61 frames after
         * the portrait fade-in before showing its choice list. Skipping those
         * waits completes the reveal/dialogue setup immediately in live play.
         * Do not skip ordinary gameplay frame waits, and do not skip the modal
         * menu loop itself (it needs its per-frame input polling). */
        if (!sr_fast_ui_enabled()) return false;
        return ret == 0x80E43Eu || ret == 0x809410u;
    }
    switch (snes_addr) {
        case 0x81AC6Bu:
        case 0x81AC79u:
        case 0x81AC7Fu:
        case 0x81AC85u:
            break;
        default:
            return false;
    }
    if (!sr_fast_ui_enabled()) return false;
    uint8_t *w = bus_get_wram();
    if (!w) return false;

    /* Mirror $81A99D's service order.  Repeat while a large $0212 tilemap
     * fill still has >0x1400 bytes left to transfer. */
    for (int guard = 0; guard < 128; guard++) {
        bool did = false;

        if (sr_wram_rd16(w, 0x0212) != 0) {
            did = true;
            uint16_t remain = sr_wram_rd16(w, 0x0228);
            uint16_t chunk = remain > 0x1400 ? 0x1400 : remain;
            if (remain > 0x1400) sr_wram_wr16(w, 0x0228, remain - 0x1400);
            else sr_wram_wr16(w, 0x0212, 0);
            uint16_t dst = sr_wram_rd16(w, 0x0226);
            for (uint16_t i = 0; i < (uint16_t)(chunk / 2); i++)
                snesrecomp_write_vram((uint16_t)(dst + i), 0xFFFF);
            sr_wram_wr16(w, 0x0226, (uint16_t)(dst + 0x0A00));
        }

        if (sr_wram_rd16(w, 0x0214) != 0) {
            did = true;
            sr_wram_wr16(w, 0x0214, 0);
            sr_vram_copy_from_wram(0x7800, w + 0x23A0, 0x0740);
        }

        if (sr_wram_rd16(w, 0x0216) != 0) {
            did = true;
            uint16_t bytes = sr_wram_rd16(w, 0x022C);
            uint16_t dst = sr_wram_rd16(w, 0x022A);
            sr_vram_copy_from_wram(dst, w + 0x2AE0, bytes);
            sr_wram_wr16(w, 0x0216, 0);
        }

        if (sr_wram_rd16(w, 0x0218) != 0) {
            did = true;
            uint16_t src = sr_wram_rd16(w, 0x022A);
            for (int i = 0; i < 8; i++) {
                uint16_t word = snesrecomp_read_vram((uint16_t)(src + i));
                w[0x2AE0 + i * 2] = (uint8_t)(word & 0xff);
                w[0x2AE1 + i * 2] = (uint8_t)(word >> 8);
            }
            sr_wram_wr16(w, 0x0218, 0);
        }

        if (!did) break;
    }
    return false;  /* let the wait routine run; its flag is now clear */
}

extern void gen_resume_register_all(void) __attribute__((weak));
extern void vm_register_all(void) __attribute__((weak));
extern void vm_resume_register_all(void) __attribute__((weak));
extern void sr_mouse_register(void) __attribute__((weak));
extern void vm_fn_808691(void) __attribute__((weak));
extern void gen_808CCF(void) __attribute__((weak));
extern void gen_80A7C2(void) __attribute__((weak));
extern void gen_80A912(void) __attribute__((weak));
extern void gen_80AA3C(void) __attribute__((weak));
extern void gen_80ABBC(void) __attribute__((weak));
extern void gen_80B1DB(void) __attribute__((weak));

#define SR_SLIME_KIND              0x0069u
#define SR_SLIME_HURTABLE_FLAG     0x2000u
#define SR_SLIME_SPELL_TARGET_FLAG 0x0004u
#define SR_SLIME_RESPAWN_SLOTS     8
#define SR_SLIME_RESPAWN_FRAMES    300u
#define SR_SLIME_RESPAWN_HEALTH    1u
#define SR_SLIME_CUE_KIND          0x00DAu
#define SR_SLIME_CUE_SCRIPT        0x007Du
#define SR_SLIME_CUE_ANIM          0u
#define SR_SLIME_CUE_FRAME         0u

#define SR_ACTIVE_LAST   0x14CCu
#define SR_ACTIVE_LIST   0x14CEu
#define SR_COMBAT_LAST   0x1FCCu
#define SR_COMBAT_LIST   0x1FCEu
#define SR_MAP_ID_ADDR   0x2DE2u

#define SR_ACTOR_KIND_BASE   0x3F04u
#define SR_ACTOR_FLAGS_BASE  0x1474u
#define SR_ACTOR_RECORD_BASE 0x13C4u
#define SR_ACTOR_TYPE_BASE   0x1526u
#define SR_ACTOR_SCRIPT_BASE 0x136Cu
#define SR_ACTOR_X           0x0E44u
#define SR_ACTOR_Y           0x0E9Cu
#define SR_ACTOR_Z           0x0EF4u
#define SR_ACTOR_VX          0x0D3Cu
#define SR_ACTOR_VY          0x0D94u
#define SR_ACTOR_VZ          0x0DECu
#define SR_ACTOR_SORT        0x0FA4u

/* Runner equipment rows: 8 bytes per runner at $7E:3C2E, with the weapon
 * number/kind/damage/range at offsets 3/5/6/7.  The Assault Rifle
 * (HK 277 A. Rifle, $0BF3) and Assault Cannon (AS-7 A. Cannon, $1B5F) are
 * originally heavy-type (kind 0) in their item scripts; promote them to the
 * Uzi's automatic weapon kind so holding fire keeps shooting. */
#define SR_RUNNER_ARMOUR_BASE       0x3C2Eu
#define SR_RUNNER_WEAPON_OFF        3u
#define SR_RUNNER_WEAPON_KIND_OFF   5u
#define SR_RUNNER_COUNT             13u
#define SR_RUNNER_ROW_BYTES         8u
#define SR_ASSAULT_RIFLE_ID         0x0BF3u
#define SR_ASSAULT_CANNON_ID        0x1B5Fu
#define SR_UZI_ID                   0x01A4u
#define SR_WEAPON_KIND_HEAVY        0u
#define SR_WEAPON_KIND_AUTO         1u

/* Bulletproof Vest shop fix.
 *
 * The map-380 gun-case wrapper ($0C9) sells the Bulletproof Vest (item actor
 * type $18A3).  Each item actor type has a 5-byte state record in WRAM whose
 * address is the 16-bit word at actor-def entry offset 1 ($8D:B032[type]);
 * for $18A3 that record is $7E:381E.  New-game initialization sets record+1
 * bit 0, the out-of-stock flag tested by shop script $28C (command $BA,
 * $80:CAFB).  The other five initially out-of-stock map-380 items have event
 * scripts that clear the bit with command $4B, but none clears it for the
 * Bulletproof Vest, so its case would otherwise always say "Out of stock:".
 * Keep bit 0 clear so the vest can be bought at any time. */
#define SR_BULLETPROOF_ACTOR_TYPE   0x18A3u
#define SR_ITEM_OUT_OF_STOCK_OFF    1u
#define SR_ITEM_OUT_OF_STOCK_BIT    0x01u

/* Per-actor-type corpse variants.
 *
 * Enemy deaths that leave a body do not use the $00A1 damage-number object.
 * Script $02D1 (used by Massive Orc combat types and some other enemies)
 * spawns object kind $0099 with script $0152 at the victim's position;
 * script $0152 shows kind $0099 frame 2 (the stock generic lying human
 * corpse) and calls command $5B to leave it as a static map decal.  Other
 * deaths use script $0090 / kind $0099 frame 0; frame 0 has eight facing
 * variants (face 0 is the small blood pool, faces 1-7 are the stock generic
 * lying corpse).  Actor type $1936 / script $0282 uses kind $0099 frame 1 for
 * the animated blood pool.
 *
 * The actor definition table at $8D:B031 (7-byte entries at $8D:B031 + actor
 * type: flags, record pointer, stock sprite kind, actor script) identifies
 * actor types.  The table below is a precomputed fast path for common enemy
 * actor types; any other actor type is resolved dynamically from the actor
 * definition table so every enemy that leaves a body gets custom art.  Every
 * mapped enemy uses the custom animated frame 1: the hand-authored Massive
 * Orc art for sprite kinds $000A/$0061/$00D4, and generated lying corpse art
 * for all other valid enemy sprite kinds (see shadowrun_enemy_corpse_art.h).
 * Each actor kind selects its living enemy palette key and its front/back
 * sprite-derived art set at runtime.  The art installer repurposes kind $0099
 * frame 1 (the animated blood-pool frame) as the custom animated corpse:
 * every step of the twelve-step death-remains timing shows the enemy corpse
 * settling from heavy static to the clean resting body.  The one stock user
 * of frame 1 (actor type $1936 / script $0282) is redirected to frame 0,
 * whose animation tables are identical, with its original frame-1 extent/z
 * header values restored on the object. */
#define SR_CORPSE_SLOTS             0x58u
#define SR_CORPSE_KIND              0x0099u
/* Frame-header world extents for the shared custom corpse frame (bytes 3..7).
 * The target scanner ($80:BC8E) derives the hand-cursor interaction box from
 * these arrays; all-zero extents collapse the box so the corpse cannot be
 * targeted or examined.  They cover the 34x14 two-cell lying sprite and leave
 * Z at 0 so the body stays on the floor; OAM placement still comes from the
 * piece-list trailer bounds. */
#define SR_CORPSE_BOUND_XMIN        (-8)
#define SR_CORPSE_BOUND_XMAX        10
#define SR_CORPSE_BOUND_YMIN        (-8)
#define SR_CORPSE_BOUND_YMAX        8
#define SR_CORPSE_BOUND_Z           0
#define SR_CORPSE_BLOOD_POOL_FRAME  1u
#define SR_CORPSE_CUSTOM_FRAME      1u
#define SR_CORPSE_GENERIC_FRAME     2u
#define SR_CORPSE_MASSIVE_ORC_FRAME SR_CORPSE_CUSTOM_FRAME
#define SR_BLOOD_POOL_ACTOR_TYPE    0x1936u
#define SR_GENERIC_CORPSE_SCRIPT    0x0152u
#define SR_BLOOD_POOL_SCRIPT        0x0090u

typedef struct {
    uint16_t actor_type;
    uint16_t actor_kind;
    uint8_t corpse_frame;
} SrCorpseDef;

static const SrCorpseDef s_corpse_defs[] = {
    /* humanoid sprite kind $0000 (8 actor types) */
    { 0x0D19u, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $231 */
    { 0x0D5Fu, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $031 */
    { 0x0D6Du, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $031 */
    { 0x0DC1u, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $031 */
    { 0x0E77u, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $07C */
    { 0x0E7Eu, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $302 */
    { 0x0F11u, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $000 */
    { 0x0FC7u, 0x0000u, SR_CORPSE_CUSTOM_FRAME },  /* script $031 */
    /* humanoid sprite kind $0006 (4 actor types) */
    { 0x05A2u, 0x0006u, SR_CORPSE_CUSTOM_FRAME },  /* script $2F3 */
    { 0x05A9u, 0x0006u, SR_CORPSE_CUSTOM_FRAME },  /* script $2DA */
    { 0x05E1u, 0x0006u, SR_CORPSE_CUSTOM_FRAME },  /* script $2F4 */
    { 0x05EFu, 0x0006u, SR_CORPSE_CUSTOM_FRAME },  /* script $2FC */
    /* humanoid sprite kind $000E (1 actor types) */
    { 0x0BADu, 0x000Eu, SR_CORPSE_CUSTOM_FRAME },  /* script $031 */
    /* humanoid sprite kind $0016 (1 actor types) */
    { 0x1C0Eu, 0x0016u, SR_CORPSE_CUSTOM_FRAME },  /* script $2E1 */
    /* humanoid sprite kind $0058 (12 actor types) */
    { 0x01B2u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $1AE */
    { 0x01B9u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $173 */
    { 0x01C0u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $1AF */
    { 0x01C7u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $17B */
    { 0x01D5u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $202 */
    { 0x01E3u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $1B9 */
    { 0x01EAu, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $176 */
    { 0x01F8u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $178 */
    { 0x01FFu, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $17C */
    { 0x0206u, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $17E */
    { 0x020Du, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $1AA */
    { 0x021Bu, 0x0058u, SR_CORPSE_CUSTOM_FRAME },  /* script $1D8 */
    /* Massive Orc sprite kind $0061 (23 actor types) */
    { 0x1308u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2D1 */
    { 0x130Fu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2D6 */
    { 0x1316u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2F9 */
    { 0x131Du, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2D1 */
    { 0x1324u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $04E */
    { 0x132Bu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $12E */
    { 0x1332u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $253 */
    { 0x1339u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $144 */
    { 0x1340u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $1DB */
    { 0x1347u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $04E */
    { 0x134Eu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $263 */
    { 0x1355u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $25B */
    { 0x135Cu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $318 */
    { 0x1363u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x136Au, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $35A */
    { 0x1371u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $323 */
    { 0x1378u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $34C */
    { 0x137Fu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0A3 */
    { 0x1386u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0A6 */
    { 0x138Du, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x1394u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $23A */
    { 0x139Bu, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $32C */
    { 0x48B5u, 0x0061u, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $E800 */
    /* humanoid sprite kind $0064 (1 actor types) */
    { 0x064Au, 0x0064u, SR_CORPSE_CUSTOM_FRAME },  /* script $072 */
    /* humanoid sprite kind $0066 (2 actor types) */
    { 0x03D4u, 0x0066u, SR_CORPSE_CUSTOM_FRAME },  /* script $238 */
    { 0x03DBu, 0x0066u, SR_CORPSE_CUSTOM_FRAME },  /* script $238 */
    /* humanoid sprite kind $006F (13 actor types) */
    { 0x03F7u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $2FF */
    { 0x03FEu, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x0421u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $23C */
    { 0x0428u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x042Fu, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $108 */
    { 0x0436u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x0444u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x044Bu, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x0452u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $308 */
    { 0x0459u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $23C */
    { 0x0460u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    { 0x0467u, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $30D */
    { 0x046Eu, 0x006Fu, SR_CORPSE_CUSTOM_FRAME },  /* script $31A */
    /* humanoid sprite kind $0070 (5 actor types) */
    { 0x0405u, 0x0070u, SR_CORPSE_CUSTOM_FRAME },  /* script $0DD */
    { 0x040Cu, 0x0070u, SR_CORPSE_CUSTOM_FRAME },  /* script $0DD */
    { 0x0413u, 0x0070u, SR_CORPSE_CUSTOM_FRAME },  /* script $0DD */
    { 0x041Au, 0x0070u, SR_CORPSE_CUSTOM_FRAME },  /* script $0DE */
    { 0x04A6u, 0x0070u, SR_CORPSE_CUSTOM_FRAME },  /* script $0DD */
    /* humanoid sprite kind $0071 (1 actor types) */
    { 0x04B4u, 0x0071u, SR_CORPSE_CUSTOM_FRAME },  /* script $38A */
    /* humanoid sprite kind $008B (1 actor types) */
    { 0x03F0u, 0x008Bu, SR_CORPSE_CUSTOM_FRAME },  /* script $0E5 */
    /* humanoid sprite kind $008C (2 actor types) */
    { 0x1474u, 0x008Cu, SR_CORPSE_CUSTOM_FRAME },  /* script $19F */
    { 0x147Bu, 0x008Cu, SR_CORPSE_CUSTOM_FRAME },  /* script $19F */
    /* humanoid sprite kind $0097 (2 actor types) */
    { 0x0317u, 0x0097u, SR_CORPSE_CUSTOM_FRAME },  /* script $09E */
    { 0x031Eu, 0x0097u, SR_CORPSE_CUSTOM_FRAME },  /* script $0C4 */
    /* humanoid sprite kind $009D (2 actor types) */
    { 0x0A6Bu, 0x009Du, SR_CORPSE_CUSTOM_FRAME },  /* script $2A6 */
    { 0x0ADBu, 0x009Du, SR_CORPSE_CUSTOM_FRAME },  /* script $360 */
    /* humanoid sprite kind $00AC (1 actor types) */
    { 0x0B4Bu, 0x00ACu, SR_CORPSE_CUSTOM_FRAME },  /* script $00E */
    /* humanoid sprite kind $00D4 (1 actor types) */
    { 0x023Eu, 0x00D4u, SR_CORPSE_CUSTOM_FRAME },  /* script $1F9 */
    /* humanoid sprite kind $0105 (1 actor types) */
    { 0x0230u, 0x0105u, SR_CORPSE_CUSTOM_FRAME },  /* script $21D */
    /* humanoid sprite kind $0106 (1 actor types) */
    { 0x146Du, 0x0106u, SR_CORPSE_CUSTOM_FRAME },  /* script $15D */
    /* humanoid sprite kind $0107 (2 actor types) */
    { 0x0CBEu, 0x0107u, SR_CORPSE_CUSTOM_FRAME },  /* script $384 */
    { 0x0CC5u, 0x0107u, SR_CORPSE_CUSTOM_FRAME },  /* script $025 */
    /* humanoid sprite kind $010D (1 actor types) */
    { 0x15A8u, 0x010Du, SR_CORPSE_CUSTOM_FRAME },  /* script $004 */
    /* Massive Orc sprite kind $000A (25 actor types) */
    { 0x08D5u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $355 */
    { 0x08DCu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x08E3u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $33E */
    { 0x08EAu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0A6 */
    { 0x08F1u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $129 */
    { 0x08F8u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0B1 */
    { 0x08FFu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $334 */
    { 0x0906u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0E0 */
    { 0x090Du, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x0914u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $326 */
    { 0x091Bu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0B1 */
    { 0x0922u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0E0 */
    { 0x0929u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $339 */
    { 0x0930u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2D1 */
    { 0x0937u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0E0 */
    { 0x093Eu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x0945u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0E0 */
    { 0x094Cu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x0953u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2D1 */
    { 0x095Au, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $0E0 */
    { 0x0961u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $31D */
    { 0x0968u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $359 */
    { 0x096Fu, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $228 */
    { 0x0976u, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
    { 0x097Du, 0x000Au, SR_CORPSE_MASSIVE_ORC_FRAME },  /* script $2CE */
};

#define SR_CORPSE_COUNT (sizeof(s_corpse_defs) / sizeof(s_corpse_defs[0]))
_Static_assert(SR_CORPSE_COUNT <= 255u,
               "corpse variant ids must fit in the uint8_t slot table");

/* Runtime only: variant id (1-based index into s_corpse_defs) for each
 * even object slot; 0 means "not a mapped corpse". */
static uint8_t s_corpse_variants[SR_CORPSE_SLOTS / 2u];
/* Stored victim facing direction + 1 for each mapped corpse slot (0 = none). */
static uint8_t s_corpse_dirs[SR_CORPSE_SLOTS / 2u];
/* Stored face variant for each mapped corpse slot (0 = face-up, 1 = face-down). */
static uint8_t s_corpse_face_down[SR_CORPSE_SLOTS / 2u];
/* Cheap PRNG state for the per-death face-up/face-down roll. */
static uint32_t s_corpse_face_rng = 0x9E3779B9u;

static bool sr_corpse_roll_face_down(uint16_t slot, uint16_t rawx,
                                     uint16_t rawy, uint16_t rawz,
                                     uint16_t dir) {
    Snes *sn = snesrecomp_get_snes();
    uint32_t frames = (sn && sn->frames) ? (uint32_t)sn->frames : 0u;
    uint32_t x = s_corpse_face_rng ^ (frames * 0x9E3779B1u) ^
                 ((uint32_t)slot << 16) ^ rawx ^ ((uint32_t)rawy << 7) ^
                 ((uint32_t)rawz << 15) ^
                 ((uint32_t)((dir + 1u) & 7u) * 0x85EBCA6Bu);
    x ^= x >> 16; x *= 0x7FEB352Du;
    x ^= x >> 15; x *= 0x846CA68Bu;
    x ^= x >> 16;
    s_corpse_face_rng = x ? x : 0x9E3779B9u;
    return (x & 1u) != 0u;   /* 50/50 face-up vs face-down */
}
/* Art set, pose, and animation step currently written into the shared
 * piece-list slot. */
static int s_corpse_piece_art = -1;
static int s_corpse_piece_pose = -1;
static int s_corpse_piece_step = -1;

static const SrCorpseDef *sr_corpse_def(uint16_t actor_type) {
    for (uint32_t i = 0; i < SR_CORPSE_COUNT; i++) {
        if (s_corpse_defs[i].actor_type == actor_type)
            return &s_corpse_defs[i];
    }
    return NULL;
}

/* Look up the generated corpse art set and living palette key for an enemy
 * sprite kind.  Art set 0 is the hand-authored Massive Orc art; art sets
 * 1..12 are generated from the living front/back sprites. */
static const SrCorpseKindArt *sr_corpse_kind_art(uint16_t actor_kind) {
    for (uint32_t i = 0; i < SR_CORPSE_KIND_ART_COUNT; i++) {
        if (s_corpse_kind_art[i].actor_kind == actor_kind)
            return &s_corpse_kind_art[i];
    }
    return NULL;
}

/* Read the stock sprite kind for any actor type from the actor definition
 * table at $8D:B031 (7-byte entries; actor type is the byte offset). */
static bool sr_corpse_actor_kind_from_rom(uint16_t actor_type,
                                          uint16_t *kind_out) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->rom || actor_type > 0x4FFFu)
        return false;
    uint32_t size = sn->cart->romSize;
    uint32_t addr = 0xB031u + actor_type;
    uint32_t bank = 0x8Du + (addr >> 16);
    uint32_t off = (((bank & 0x7Fu) << 15) | (addr & 0x7FFFu)) &
                   (size - 1u);
    if (off + 5u > size) return false;
    uint16_t kind = (uint16_t)(sn->cart->rom[off + 3u] |
                               ((uint16_t)sn->cart->rom[off + 4u] << 8));
    if (kind > 0x200u) return false;
    if (kind_out) *kind_out = kind;
    return true;
}

/* Resolve an actor type to its corpse art set.  The precomputed
 * s_corpse_defs[] table is used first; any other actor type falls back to the
 * actor definition table so every enemy that leaves a default body is covered. */
static const SrCorpseKindArt *sr_corpse_art_for_actor_type(
        uint16_t actor_type, uint16_t *kind_out) {
    const SrCorpseDef *def = sr_corpse_def(actor_type);
    uint16_t kind = 0;
    if (def) {
        kind = def->actor_kind;
    } else if (!sr_corpse_actor_kind_from_rom(actor_type, &kind)) {
        return NULL;
    }
    const SrCorpseKindArt *art = sr_corpse_kind_art(kind);
    if (art && kind_out) *kind_out = kind;
    return art;
}

/* Persist the corpse art selection in the object slot's record-pointer field
 * ($13C4 + slot), which is unused for kind $0099 remains.  This keeps the
 * art set, horizontal pose direction, and face variant across save-state
 * loads and process restarts; the living palette key remains in the object's
 * $1264 field.  Layout:
 *   bit 15      magic
 *   bit 14      face-down
 *   bit 13      pose direction (0=E, 1=W)
 *   bits 0-7    art set 0..255
 */
#define SR_CORPSE_META_ADDR 0x13C4u
/* Facing directions 0..7: 0=SE, 1=S, 2=SW, 3=W, 4=NW, 5=N, 6=NE, 7=E.
 * Match the stock generic-corpse grouping: dirs 1-4 use W, dirs 5,6,7,0 use E.
 * This keeps S/N-facing bodies horizontal instead of vertical. */
static const uint8_t s_massive_orc_dir_pose[8] = {
    0, 1, 1, 1, 1, 0, 0, 0
};

static uint16_t sr_corpse_encode_meta(uint8_t art_set, uint8_t pose_dir,
                                      bool face_down) {
    return (uint16_t)(0x8000u |
                      (face_down ? 0x4000u : 0u) |
                      ((uint16_t)(pose_dir & 1u) << 13) |
                      (uint16_t)art_set);
}

static bool sr_corpse_decode_meta(uint16_t meta, uint8_t *art_set,
                                  uint8_t *pose_dir, bool *face_down) {
    if ((meta & 0x8000u) == 0u) return false;
    uint8_t decoded_art = (uint8_t)(meta & 0xFFu);
    if (decoded_art > SR_ENEMY_CORPSE_ART_SET_COUNT) return false;
    if (art_set) *art_set = decoded_art;
    if (pose_dir) *pose_dir = (uint8_t)((meta >> 13) & 1u);
    if (face_down) *face_down = (meta & 0x4000u) != 0u;
    return true;
}

/* Public helpers for per-variant corpse graphics and for tests. */
uint16_t sr_corpse_variant_for_actor_type(uint16_t actor_type) {
    const SrCorpseDef *def = sr_corpse_def(actor_type);
    if (!def) return 0;
    return (uint16_t)((def - s_corpse_defs) + 1);
}

uint8_t sr_corpse_variant_for_slot(uint16_t actor) {
    if (actor >= SR_CORPSE_SLOTS || (actor & 1u)) return 0;
    return s_corpse_variants[actor >> 1];
}



typedef struct {
    bool active;
    uint16_t actor;
    uint16_t map_id;
    uint16_t record;
    uint16_t type_id;
    uint16_t script_slot;
    uint16_t x, y, z;
    uint16_t flags;
    uint16_t sort;
    uint8_t health;
    uint32_t frames_left;
} SrSlimeRespawn;

static SrSlimeRespawn s_slime_respawns[SR_SLIME_RESPAWN_SLOTS];

static bool sr_actor_in_list(const uint8_t *w, uint32_t last_addr,
                             uint32_t list_addr, uint16_t actor,
                             uint16_t max_last) {
    uint16_t last = sr_wram_rd16(w, last_addr);
    if (last & 0x8000u) return false;
    if (last > max_last) last = max_last;
    for (uint16_t off = 0; off <= last; off += 2u) {
        if (sr_wram_rd16(w, list_addr + off) == actor) return true;
    }
    return false;
}

static bool sr_list_remove(uint8_t *w, uint32_t last_addr, uint32_t list_addr,
                           uint16_t actor, uint16_t max_last) {
    uint16_t last = sr_wram_rd16(w, last_addr);
    if (last & 0x8000u) return false;
    if (last > max_last) last = max_last;
    for (uint16_t off = 0; off <= last; off += 2u) {
        if (sr_wram_rd16(w, list_addr + off) != actor) continue;
        for (uint16_t j = off; j < last; j += 2u) {
            sr_wram_wr16(w, list_addr + j,
                         sr_wram_rd16(w, list_addr + j + 2u));
        }
        sr_wram_wr16(w, last_addr, (uint16_t)(last - 2u));
        return true;
    }
    return false;
}

static bool sr_list_add(uint8_t *w, uint32_t last_addr, uint32_t list_addr,
                        uint16_t actor, uint16_t max_last) {
    if (sr_actor_in_list(w, last_addr, list_addr, actor, max_last)) return true;
    uint16_t last = sr_wram_rd16(w, last_addr);
    uint16_t off;
    if (last & 0x8000u) {
        off = 0;
    } else {
        if (last > max_last) last = max_last;
        if (last + 2u > max_last) return false;
        off = (uint16_t)(last + 2u);
    }
    sr_wram_wr16(w, list_addr + off, actor);
    sr_wram_wr16(w, last_addr, off);
    return true;
}

static bool sr_actor_active(const uint8_t *w, uint16_t actor) {
    return sr_actor_in_list(w, SR_ACTIVE_LAST, SR_ACTIVE_LIST, actor, 0x56u);
}

static bool sr_spell_damage_context(const uint8_t *w) {
    static const struct { uint8_t bank; uint16_t code; } kSpellScripts[] = {
        {0x83u, 0xDFE4u}, /* Powerball (player) */
        {0x83u, 0xE06Fu}, /* Heal */
        {0x83u, 0xE10Du}, /* Invisibility */
        {0x83u, 0xE17Du}, /* Armor */
        {0x83u, 0xE333u}, /* Summon spirit (player) */
        {0x83u, 0xE4ACu}, /* Freeze */
        {0x82u, 0xFDF2u}, /* Powerball (companion) */
        {0x82u, 0xFE7Bu}, /* Heal (companion) */
        {0x82u, 0xFF19u}, /* Invisibility (companion) */
        {0x83u, 0xDBC5u}, /* Armor (companion) */
        {0x83u, 0xDD85u}, /* Summon spirit (companion) */
        {0x83u, 0xDEF3u}, /* Freeze (companion) */
    };
    uint16_t slot = sr_wram_rd16(w, 0x026Cu);
    if (slot >= 0x58u) return false;
    uint16_t base = sr_wram_rd16(w, 0x026Eu + slot);
    if (base >= 0x1FFFCu) return false;
    uint8_t bank = w[base + 2u];
    uint16_t code = sr_wram_rd16(w, base);
    for (unsigned i = 0; i < sizeof(kSpellScripts) / sizeof(kSpellScripts[0]); i++) {
        if (kSpellScripts[i].bank == bank && kSpellScripts[i].code == code) {
            return true;
        }
    }
    return false;
}

static SrSlimeRespawn *sr_find_respawn(uint16_t actor) {
    for (int i = 0; i < SR_SLIME_RESPAWN_SLOTS; i++) {
        if (s_slime_respawns[i].active &&
            s_slime_respawns[i].actor == actor) {
            return &s_slime_respawns[i];
        }
    }
    return NULL;
}

static void sr_clear_controller_death_event(uint8_t *w, uint16_t script_slot) {
    uint16_t s = script_slot;
    for (int guard = 0; guard < 32 && s < 0x58u; guard++) {
        uint16_t events = sr_wram_rd16(w, 0x0C7Eu + s);
        if (events & 0x0800u) {
            sr_wram_wr16(w, 0x0C7Eu + s, (uint16_t)(events & ~0x0800u));
        }
        int16_t wait = (int16_t)sr_wram_rd16(w, 0x0BBEu + s);
        if (wait >= 0) break;
        uint16_t next = sr_wram_rd16(w, 0x038Eu + s);
        if (next >= 0x58u || next == s) break;
        s = next;
    }
}

static void sr_hide_slime(uint8_t *w, uint16_t actor, uint8_t health) {
    SrSlimeRespawn *slot = NULL;
    for (int i = 0; i < SR_SLIME_RESPAWN_SLOTS; i++) {
        if (!s_slime_respawns[i].active) {
            slot = &s_slime_respawns[i];
            break;
        }
    }
    if (!slot) return;

    uint16_t script_slot = sr_wram_rd16(w, SR_ACTOR_SCRIPT_BASE + actor);
    uint16_t x = sr_wram_rd16(w, SR_ACTOR_X + actor);
    uint16_t y = sr_wram_rd16(w, SR_ACTOR_Y + actor);
    uint16_t z = sr_wram_rd16(w, SR_ACTOR_Z + actor);
    uint16_t flags = sr_wram_rd16(w, SR_ACTOR_FLAGS_BASE + actor);
    uint16_t sort = sr_wram_rd16(w, SR_ACTOR_SORT + actor);

    /* Keep the original placement in actor fields that remain part of the
     * savestate, so a savestate made during the respawn delay can recover. */
    sr_wram_wr16(w, SR_ACTOR_VX + actor, x);
    sr_wram_wr16(w, SR_ACTOR_VY + actor, y);
    sr_wram_wr16(w, SR_ACTOR_VZ + actor, z);
    sr_wram_wr16(w, SR_ACTOR_SORT + actor,
                 (uint16_t)(0x8000u | SR_SLIME_RESPAWN_FRAMES));
    sr_wram_wr16(w, SR_ACTOR_X + actor, 0x7000u);
    sr_wram_wr16(w, SR_ACTOR_Y + actor, 0x7000u);
    sr_wram_wr16(w, SR_ACTOR_Z + actor, 0x0100u);

    sr_list_remove(w, SR_ACTIVE_LAST, SR_ACTIVE_LIST, actor, 0x56u);
    sr_list_remove(w, SR_COMBAT_LAST, SR_COMBAT_LIST, actor, 0x16u);
    if (script_slot < 0x58u) {
        sr_clear_controller_death_event(w, script_slot);
    }

    *slot = (SrSlimeRespawn){
        .active = true,
        .actor = actor,
        .map_id = sr_wram_rd16(w, SR_MAP_ID_ADDR),
        .record = sr_wram_rd16(w, SR_ACTOR_RECORD_BASE + actor),
        .type_id = sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + actor),
        .script_slot = script_slot,
        .x = x,
        .y = y,
        .z = z,
        .flags = flags,
        .sort = sort,
        .health = health,
        .frames_left = SR_SLIME_RESPAWN_FRAMES,
    };
}

static void sr_respawn_slime(uint8_t *w, SrSlimeRespawn *slot) {
    uint16_t actor = slot->actor;
    if (slot->record != 0 && (uint32_t)slot->record + 2u < 0x20000u) {
        w[slot->record + 2u] = slot->health;
    }
    sr_wram_wr16(w, SR_ACTOR_X + actor, slot->x);
    sr_wram_wr16(w, SR_ACTOR_Y + actor, slot->y);
    sr_wram_wr16(w, SR_ACTOR_Z + actor, slot->z);
    sr_wram_wr16(w, SR_ACTOR_VX + actor, 0);
    sr_wram_wr16(w, SR_ACTOR_VY + actor, 0);
    sr_wram_wr16(w, SR_ACTOR_VZ + actor, 0);
    sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor,
                 (uint16_t)((slot->flags | 0x8000u |
                             SR_SLIME_SPELL_TARGET_FLAG) &
                            ~SR_SLIME_HURTABLE_FLAG));
    sr_wram_wr16(w, SR_ACTOR_SORT + actor, slot->sort);
    sr_list_add(w, SR_ACTIVE_LAST, SR_ACTIVE_LIST, actor, 0x56u);
    sr_list_add(w, SR_COMBAT_LAST, SR_COMBAT_LIST, actor, 0x16u);
    slot->active = false;
}

static bool sr_respawn_cue_due(uint32_t frames_left) {
    return frames_left == 120u || frames_left == 96u ||
           frames_left == 72u || frames_left == 48u || frames_left == 24u;
}

static void sr_spawn_respawn_cue(uint8_t *w, const SrSlimeRespawn *slot) {
    if (!gen_80A7C2) return;
    SnesCpu saved = g_cpu;
    uint8_t saved_dp[0x0Cu];
    for (unsigned i = 0; i < sizeof(saved_dp); i++) saved_dp[i] = w[i];

    /* The game's heal effect (kind $DA, animation 0) is a small cluster of
     * sparkles.  Reuse it with the neutral wait/despawn script $7D so the
     * respawn point visibly shimmers before the slime returns. */
    g_cpu.DP = 0;
    g_cpu.flag_M = false;
    g_cpu.flag_X = false;
    sr_wram_wr16(w, 0x00u, SR_SLIME_CUE_KIND);
    sr_wram_wr16(w, 0x02u, (uint16_t)((slot->x + 2u) >> 2));
    sr_wram_wr16(w, 0x04u, (uint16_t)((slot->y + 2u) >> 2));
    sr_wram_wr16(w, 0x06u, (uint16_t)((slot->z + 2u) >> 2));
    sr_wram_wr16(w, 0x08u, SR_SLIME_CUE_SCRIPT);
    gen_80A7C2();
    uint16_t cue_actor = sr_wram_rd16(w, 0x00u);
    if (gen_80A912 && gen_80AA3C && cue_actor < 0x58u) {
        g_cpu.DP = 0;
        sr_wram_wr16(w, 0x00u, cue_actor);
        sr_wram_wr16(w, 0x02u, SR_SLIME_CUE_ANIM);
        gen_80A912();
        g_cpu.DP = 0;
        sr_wram_wr16(w, 0x00u, cue_actor);
        sr_wram_wr16(w, 0x02u, SR_SLIME_CUE_FRAME);
        gen_80AA3C();
    }
    for (unsigned i = 0; i < sizeof(saved_dp); i++) w[i] = saved_dp[i];
    g_cpu = saved;
}

static void sr_slime_respawn_tick(void) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    uint16_t map_id = sr_wram_rd16(w, SR_MAP_ID_ADDR);

    /* Slimes normally omit the $8000 "valid spell target" flag.  Keep it set
     * while they are active so magic targeting and spell area damage work. */
    for (uint16_t actor = 0; actor < 0x58u; actor += 2u) {
        if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) != SR_SLIME_KIND) continue;
        if (!sr_actor_active(w, actor)) continue;
        uint16_t flags = sr_wram_rd16(w, SR_ACTOR_FLAGS_BASE + actor);
        if (!(flags & 0x8000u)) {
            sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor,
                         (uint16_t)(flags | 0x8000u));
        }
    }

    /* Recover a hidden slime from a savestate if the RAM table was lost. */
    for (uint16_t actor = 0; actor < 0x58u; actor += 2u) {
        if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) != SR_SLIME_KIND) continue;
        uint16_t sort = sr_wram_rd16(w, SR_ACTOR_SORT + actor);
        if (!(sort & 0x8000u) || sr_actor_active(w, actor)) continue;
        if (sr_find_respawn(actor)) continue;
        for (int i = 0; i < SR_SLIME_RESPAWN_SLOTS; i++) {
            if (s_slime_respawns[i].active) continue;
            s_slime_respawns[i] = (SrSlimeRespawn){
                .active = true,
                .actor = actor,
                .map_id = map_id,
                .record = sr_wram_rd16(w, SR_ACTOR_RECORD_BASE + actor),
                .type_id = sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + actor),
                .script_slot = sr_wram_rd16(w, SR_ACTOR_SCRIPT_BASE + actor),
                .x = sr_wram_rd16(w, SR_ACTOR_VX + actor),
                .y = sr_wram_rd16(w, SR_ACTOR_VY + actor),
                .z = sr_wram_rd16(w, SR_ACTOR_VZ + actor),
                .flags = sr_wram_rd16(w, SR_ACTOR_FLAGS_BASE + actor),
                .sort = 0,
                .health = SR_SLIME_RESPAWN_HEALTH,
                .frames_left = (uint32_t)(sort & 0x7FFFu),
            };
            break;
        }
    }

    for (int i = 0; i < SR_SLIME_RESPAWN_SLOTS; i++) {
        SrSlimeRespawn *slot = &s_slime_respawns[i];
        if (!slot->active) continue;
        uint16_t actor = slot->actor;

        if (slot->map_id != map_id) {
            if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) == SR_SLIME_KIND) {
                sr_list_remove(w, SR_ACTIVE_LAST, SR_ACTIVE_LIST, actor, 0x56u);
                sr_list_remove(w, SR_COMBAT_LAST, SR_COMBAT_LIST, actor, 0x16u);
                sr_wram_wr16(w, SR_ACTOR_KIND_BASE + actor, 0xFFFFu);
                sr_wram_wr16(w, SR_ACTOR_SCRIPT_BASE + actor, 0xFFFFu);
            }
            slot->active = false;
            continue;
        }

        if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) != SR_SLIME_KIND ||
            sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + actor) != slot->type_id ||
            sr_wram_rd16(w, SR_ACTOR_RECORD_BASE + actor) != slot->record ||
            sr_wram_rd16(w, SR_ACTOR_SCRIPT_BASE + actor) != slot->script_slot) {
            if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) == SR_SLIME_KIND) {
                sr_wram_wr16(w, SR_ACTOR_KIND_BASE + actor, 0xFFFFu);
                sr_wram_wr16(w, SR_ACTOR_SCRIPT_BASE + actor, 0xFFFFu);
            }
            slot->active = false;
            continue;
        }

        if (slot->frames_left > 0) {
            if (sr_respawn_cue_due(slot->frames_left)) {
                sr_spawn_respawn_cue(w, slot);
            }
            slot->frames_left--;
            sr_wram_wr16(w, SR_ACTOR_SORT + actor,
                         (uint16_t)(0x8000u | (slot->frames_left & 0x7FFFu)));
            if (slot->frames_left > 0) continue;
        }
        sr_respawn_slime(w, slot);
    }
}

/* Keep the purchasable assault weapons and Uzi on the correct automatic-fire
 * kind regardless of how/when their runner row was populated (shop purchase,
 * scripted equip, or an existing save).  The Uzi is always the automatic kind
 * (its own item script and original behavior); the Assault Rifle and Assault
 * Cannon follow Options -> Assault Auto, restoring their original heavy kind
 * when it is OFF.  Only the kind byte is touched; damage and range remain as
 * authored. */
static void sr_assault_auto_tick(uint8_t *w) {
    uint8_t assault_kind = platform_assault_auto_fire_enabled()
                               ? SR_WEAPON_KIND_AUTO
                               : SR_WEAPON_KIND_HEAVY;
    for (uint32_t i = 0; i < SR_RUNNER_COUNT; i++) {
        uint32_t base = SR_RUNNER_ARMOUR_BASE + i * SR_RUNNER_ROW_BYTES;
        uint16_t weapon = sr_wram_rd16(w, base + SR_RUNNER_WEAPON_OFF);
        uint8_t kind;
        if (weapon == SR_UZI_ID)
            kind = SR_WEAPON_KIND_AUTO;
        else if (weapon == SR_ASSAULT_RIFLE_ID ||
                 weapon == SR_ASSAULT_CANNON_ID)
            kind = assault_kind;
        else
            continue;
        if (w[base + SR_RUNNER_WEAPON_KIND_OFF] != kind)
            w[base + SR_RUNNER_WEAPON_KIND_OFF] = kind;
    }
}

/* Resolve the WRAM offset of an item actor type's 5-byte state record from
 * the actor definition table at $8D:B031 (word at entry offset 1). */
static uint32_t sr_item_state_record_from_rom(uint16_t actor_type) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->rom || actor_type > 0x4FFFu)
        return 0;
    uint32_t size = sn->cart->romSize;
    uint32_t addr = 0xB031u + (uint32_t)actor_type;
    uint32_t bank = 0x8Du + (addr >> 16);
    uint32_t off = (((bank & 0x7Fu) << 15) | (addr & 0x7FFFu)) &
                   (size - 1u);
    if (off + 3u > size) return 0;
    return (uint32_t)sn->cart->rom[off + 1u] |
           ((uint32_t)sn->cart->rom[off + 2u] << 8);
}

/* Keep the Bulletproof Vest's out-of-stock flag clear so the map-380 shop
 * case can always sell it (see the SR_BULLETPROOF_* comment above). */
static void sr_bulletproof_stock_tick(uint8_t *w) {
    static bool resolved;
    static uint32_t record;
    if (!resolved) {
        record = sr_item_state_record_from_rom(SR_BULLETPROOF_ACTOR_TYPE);
        if (!record) return;
        resolved = true;
    }
    uint32_t off = record + SR_ITEM_OUT_OF_STOCK_OFF;
    if (off >= 0x20000u) return;
    if (w[off] & SR_ITEM_OUT_OF_STOCK_BIT)
        w[off] &= (uint8_t)~SR_ITEM_OUT_OF_STOCK_BIT;
}

/* Map a spawned death-remains object ($0099 / script $0152 or $0090) to its
 * victim's corpse variant.  We match the spawn coordinates against actor
 * slots (script $0152 runs after command $B8 cleared the actor's object kind,
 * while script $0090 runs before the actor is removed; its type and
 * coordinates remain in the actor arrays either way) and record the variant
 * on the new object slot.  The command $D1 wrapper then substitutes the
 * custom frame for variants whose art is not the stock generic corpse. */
static void sr_corpse_spawn_wrapper(void) {
    uint8_t *w = bus_get_wram();
    uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
    uint16_t spawn_kind = 0, spawn_script = 0;
    uint16_t rawx = 0, rawy = 0, rawz = 0;
    uint16_t variant = 0;
    uint16_t victim_dir = 0;
    bool have_victim_dir = false;
    const SrCorpseKindArt *victim_art = NULL;
    uint16_t victim_kind = 0;

    if (w) {
        spawn_kind = sr_wram_rd16(w, (uint32_t)((dp + 0u) & 0xFFFFu));
        spawn_script = sr_wram_rd16(w, (uint32_t)((dp + 8u) & 0xFFFFu));
        if (spawn_kind == SR_CORPSE_KIND &&
            (spawn_script == SR_GENERIC_CORPSE_SCRIPT ||
             spawn_script == SR_BLOOD_POOL_SCRIPT)) {
            rawx = sr_wram_rd16(w, (uint32_t)((dp + 2u) & 0xFFFFu));
            rawy = sr_wram_rd16(w, (uint32_t)((dp + 4u) & 0xFFFFu));
            rawz = sr_wram_rd16(w, (uint32_t)((dp + 6u) & 0xFFFFu));
            if (spawn_script == SR_BLOOD_POOL_SCRIPT) {
                /* Scripts $0068/$035C pass the victim's actor slot in the x
                 * argument; script $0090 later copies the actor's real
                 * coordinates onto the spawned object with command $82. */
                uint16_t slot = rawx;
                if (slot < SR_CORPSE_SLOTS && (slot & 1u) == 0u) {
                    uint16_t type = sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + slot);
                    const SrCorpseDef *def = sr_corpse_def(type);
                    const SrCorpseKindArt *art =
                        sr_corpse_art_for_actor_type(type, &victim_kind);
                    if (art) {
                        if (def)
                            variant = (uint16_t)((def - s_corpse_defs) + 1u);
                        victim_art = art;
                        victim_dir = sr_wram_rd16(w, 0x11B4u + slot) & 7u;
                        have_victim_dir = true;
                    }
                }
            } else {
                uint16_t match_slot = 0xFFFFu;
                const SrCorpseDef *match_def = NULL;
                const SrCorpseKindArt *match_art = NULL;
                uint16_t match_kind = 0;
                uint16_t fallback_slot = 0xFFFFu;
                const SrCorpseDef *fallback_def = NULL;
                const SrCorpseKindArt *fallback_art = NULL;
                uint16_t fallback_kind = 0;
                for (uint16_t slot = 0; slot < SR_CORPSE_SLOTS; slot += 2u) {
                    uint16_t type = sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + slot);
                    uint16_t kind = 0;
                    const SrCorpseKindArt *art =
                        sr_corpse_art_for_actor_type(type, &kind);
                    if (!art) continue;
                    const SrCorpseDef *def = sr_corpse_def(type);
                    if ((sr_wram_rd16(w, SR_ACTOR_X + slot) >> 2) != rawx ||
                        (sr_wram_rd16(w, SR_ACTOR_Y + slot) >> 2) != rawy ||
                        (sr_wram_rd16(w, SR_ACTOR_Z + slot) >> 2) != rawz) continue;
                    /* Prefer the slot that still has the living sprite kind;
                     * stale same-coordinate slots can have a default dir 0. */
                    if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + slot) == kind) {
                        match_slot = slot;
                        match_def = def;
                        match_art = art;
                        match_kind = kind;
                        break;
                    }
                    if (fallback_slot == 0xFFFFu) {
                        fallback_slot = slot;
                        fallback_def = def;
                        fallback_art = art;
                        fallback_kind = kind;
                    }
                }
                if (match_slot == 0xFFFFu) {
                    match_slot = fallback_slot;
                    match_def = fallback_def;
                    match_art = fallback_art;
                    match_kind = fallback_kind;
                }
                if (match_slot != 0xFFFFu) {
                    if (match_def)
                        variant = (uint16_t)((match_def - s_corpse_defs) + 1u);
                    victim_art = match_art;
                    victim_kind = match_kind;
                    victim_dir = sr_wram_rd16(w, 0x11B4u + match_slot) & 7u;
                    have_victim_dir = true;
                }
            }
        }
    }

    /* Mark the pending death effect before calling the original spawn
     * routine: the lifted function can yield at a frame boundary, in which
     * case code after the call would not run.  The death script queues the
     * shared enemy death effect on the same/next frame.  Art set 0 is the
     * large Orc enemy; actor kind $0058 is the large Troll (Troll Decker). */
    if (victim_art) {
        if (victim_art->art_set == 0u)
            sr_death_sound_mark(SR_DEATH_SOUND_ORC);
        else if (victim_kind == SR_TROLL_ENEMY_KIND)
            sr_death_sound_mark(SR_DEATH_SOUND_TROLL);
    }

    if (gen_80A7C2) gen_80A7C2();

    if (w) {
        uint16_t slot = sr_wram_rd16(w, (uint32_t)((dp + 0u) & 0xFFFFu));
        if (slot < SR_CORPSE_SLOTS && (slot & 1u) == 0u) {
            if (!victim_art) {
                /* Reused slot for a non-custom remains object (e.g. the
                 * animated blood-pool actor): drop stale metadata. */
                sr_wram_wr16(w, SR_CORPSE_META_ADDR + slot, 0u);
            }
            s_corpse_variants[slot >> 1] =
                (variant != 0u && variant <= 255u) ? (uint8_t)variant : 0;
            s_corpse_dirs[slot >> 1] =
                have_victim_dir ? (uint8_t)((victim_dir & 7u) + 1u) : 0u;
            s_corpse_face_down[slot >> 1] = 0u;
            /* Script $0152 does not copy the victim's facing direction onto
             * the spawned remains; do it here for directional custom art. */
            if (victim_art) {
                if (have_victim_dir) {
                    sr_wram_wr16(w, 0x11B4u + slot, victim_dir & 7u);
                }
                s_corpse_face_down[slot >> 1] =
                    sr_corpse_roll_face_down(slot, rawx, rawy, rawz,
                                             victim_dir & 7u) ? 1u : 0u;
                uint8_t dir = have_victim_dir
                                  ? (uint8_t)(victim_dir & 7u)
                                  : (uint8_t)(sr_wram_rd16(w, 0x11B4u + slot) & 7u);
                uint8_t pose_dir = s_massive_orc_dir_pose[dir];
                sr_wram_wr16(w, SR_CORPSE_META_ADDR + slot,
                             sr_corpse_encode_meta(
                                 victim_art->art_set, pose_dir,
                                 s_corpse_face_down[slot >> 1] != 0u));
                sr_wram_wr16(w, 0x1264u + slot, victim_art->palette_key);
            }
        }
    }
}

/* Command $D1 sets an object's frame/direction.  Script $0152 requests the
 * generic corpse frame 2 and script $0090 requests frame 0 (directional
 * generic corpse/blood pool); for a mapped enemy corpse slot, redirect either
 * to the custom animated frame 1.  The stock animated blood-pool actor
 * (type $1936) is the only other frame-1 user: point it at the identical
 * frame 0 tables and restore the frame-1 extent/z values afterwards. */
static void sr_corpse_frame_wrapper(void) {
    uint8_t *w = bus_get_wram();
    uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
    bool restore_blood_pool_frame = false;
    uint16_t blood_pool_slot = 0;
    bool set_palette_key = false;
    uint16_t palette_slot = 0;
    uint8_t palette_key = 0;
    if (w) {
        uint16_t slot = sr_wram_rd16(w, (uint32_t)((dp + 0u) & 0xFFFFu));
        uint16_t frame = sr_wram_rd16(w, (uint32_t)((dp + 2u) & 0xFFFFu));
        if (slot < SR_CORPSE_SLOTS && (slot & 1u) == 0u) {
            uint8_t variant = s_corpse_variants[slot >> 1];
            if (variant != 0u && variant <= SR_CORPSE_COUNT) {
                const SrCorpseDef *def = &s_corpse_defs[variant - 1u];
                uint8_t want = def->corpse_frame;
                if (want == SR_CORPSE_CUSTOM_FRAME &&
                    (frame == 0u || frame == SR_CORPSE_GENERIC_FRAME) &&
                    want != (uint8_t)frame) {
                    sr_wram_wr16(w, (uint32_t)((dp + 2u) & 0xFFFFu), want);
                }
                const SrCorpseKindArt *art =
                    sr_corpse_kind_art(def->actor_kind);
                if (art) {
                    palette_slot = slot;
                    palette_key = art->palette_key;
                    set_palette_key = true;
                }
            } else {
                uint8_t meta_art = 0, meta_dir = 0;
                bool meta_face = false;
                if (sr_corpse_decode_meta(
                        sr_wram_rd16(w, SR_CORPSE_META_ADDR + slot),
                        &meta_art, &meta_dir, &meta_face)) {
                    if (frame == 0u || frame == SR_CORPSE_GENERIC_FRAME) {
                        sr_wram_wr16(w, (uint32_t)((dp + 2u) & 0xFFFFu),
                                     SR_CORPSE_CUSTOM_FRAME);
                    }
                    palette_slot = slot;
                    palette_key = w[0x1264u + slot];
                    set_palette_key = true;
                } else if (frame == SR_CORPSE_BLOOD_POOL_FRAME &&
                           sr_wram_rd16(w, SR_ACTOR_TYPE_BASE + slot) ==
                               SR_BLOOD_POOL_ACTOR_TYPE) {
                    sr_wram_wr16(w, (uint32_t)((dp + 2u) & 0xFFFFu), 0u);
                    blood_pool_slot = slot;
                    restore_blood_pool_frame = true;
                }
            }
        }
    }
    if (gen_80D12C) gen_80D12C();
    if (w && set_palette_key) {
        /* Frame 1's header carries the orc palette key; override it with the
         * living enemy palette key for this corpse's actor kind. */
        sr_wram_wr16(w, 0x1264u + palette_slot, palette_key);
    }
    if (w && restore_blood_pool_frame) {
        /* Original kind $0099 frame-1 header bytes 3..7: FC 05 F8 08 04. */
        const uint32_t slot = blood_pool_slot;
        sr_wram_wr16(w, 0x421Cu + slot, 0xFFFCu);
        sr_wram_wr16(w, 0x4274u + slot, 0x0005u);
        sr_wram_wr16(w, 0x42CCu + slot, 0xFFF8u);
        sr_wram_wr16(w, 0x4324u + slot, 0x0008u);
        sr_wram_wr16(w, 0x437Cu + slot, 0x0004u);
    }
}

/* Apply the shared custom corpse frame's targetable world extents to an
 * object.  Called both when a custom corpse frame is selected and every NMI
 * so existing save states created when these extents were zero still become
 * targetable/interactive. */
static void sr_corpse_apply_bounds(uint8_t *w, uint16_t slot) {
    if (!w || slot >= SR_CORPSE_SLOTS) return;
    sr_wram_wr16(w, 0x421Cu + slot, (uint16_t)(int16_t)SR_CORPSE_BOUND_XMIN);
    sr_wram_wr16(w, 0x4274u + slot, (uint16_t)(int16_t)SR_CORPSE_BOUND_XMAX);
    sr_wram_wr16(w, 0x42CCu + slot, (uint16_t)(int16_t)SR_CORPSE_BOUND_YMIN);
    sr_wram_wr16(w, 0x4324u + slot, (uint16_t)(int16_t)SR_CORPSE_BOUND_YMAX);
    sr_wram_wr16(w, 0x437Cu + slot, (uint16_t)(int16_t)SR_CORPSE_BOUND_Z);
}

/* Drop variant bookkeeping when a custom corpse slot is reused/removed, and
 * keep custom corpse cursor bounds intact after save-state loads. */
static void sr_corpse_tick(uint8_t *w) {
    for (uint16_t slot = 0; slot < SR_CORPSE_SLOTS; slot += 2u) {
        uint8_t variant = s_corpse_variants[slot >> 1];
        if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + slot) != SR_CORPSE_KIND) {
            if (variant != 0) {
                s_corpse_variants[slot >> 1] = 0;
                s_corpse_dirs[slot >> 1] = 0;
                s_corpse_face_down[slot >> 1] = 0;
            }
            continue;
        }
        if ((sr_wram_rd16(w, 0x1054u + slot) & 0x7FFFu) !=
            SR_CORPSE_CUSTOM_FRAME) continue;
        bool custom = variant != 0;
        if (!custom) {
            uint8_t art = 0, dir = 0;
            bool face_down = false;
            custom = sr_corpse_decode_meta(
                sr_wram_rd16(w, SR_CORPSE_META_ADDR + slot),
                &art, &dir, &face_down);
        }
        if (custom) sr_corpse_apply_bounds(w, slot);
    }
}

/* Four horizontal lying poses for every custom corpse: face-up/face-down
 * x east/west.  Vertical poses (straight up/down) looked wrong in the
 * isometric view, so every direction uses one of these horizontal
 * orientations; each pose swaps the cells and/or supplies its own trailer:
 *   0 E face-up    1 W face-up
 *   2 E face-down  3 W face-down
 * W swaps the cells and sets 0x40 H-flip on each cell. */
typedef struct {
    const uint16_t (*steps)[4];
    bool swap_cells;
    uint8_t trailer[5];
} SrCorpsePose;

static const SrCorpsePose s_massive_orc_poses[4] = {
    { s_massive_orc_corpse_steps,  false, { 0x22, 0x0E, 0x12, 0x00, 0x00 } }, /* E up */
    { s_massive_orc_corpse_steps,  true,  { 0x22, 0x0E, 0x12, 0x40, 0x40 } }, /* W up */
    { s_massive_orc_corpse_fsteps, false, { 0x22, 0x0E, 0x12, 0x00, 0x00 } }, /* E down */
    { s_massive_orc_corpse_fsteps, true,  { 0x22, 0x0E, 0x12, 0x40, 0x40 } }, /* W down */
};



/* Left/right glitch stage for each of the twelve death-remains steps.  The
 * generated art sets use the same stage progression as the hand-authored orc
 * art: heavy static at spawn, settling to the clean stage 0 corpse. */
static const uint8_t s_corpse_stage_pattern[12][2] = {
    { 3, 3 }, { 3, 2 }, { 2, 3 }, { 2, 2 }, { 3, 1 }, { 1, 3 },
    { 2, 1 }, { 1, 2 }, { 2, 0 }, { 1, 1 }, { 1, 0 }, { 0, 0 },
};

/* Virtual tile word for one generated corpse block.  The tile-upload wrapper
 * intercepts the virtual source banks/ranges and serves the block from
 * s_enemy_corpse_tiles. */
static uint16_t sr_corpse_virtual_word(uint32_t block_index) {
    for (uint32_t r = 0; r < SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT; r++) {
        uint32_t start = s_enemy_corpse_virtual_start[r];
        uint32_t count = s_enemy_corpse_virtual_count[r];
        if (block_index < start + count) {
            uint32_t addr = (s_enemy_corpse_virtual_base[r] +
                             (block_index - start)) * 64u;
            return (uint16_t)((addr & 0xFFC0u) |
                              s_enemy_corpse_virtual_low6[r]);
        }
    }
    return 0u;
}

/* Rewrite the shared 14-byte piece-list slot so it selects the tile strips
 * and pose trailer for one animation step.  Projection/OAM building and the
 * animation tick both call this per object, so the slot can be shared while
 * corpses facing different directions render independently. */
static void sr_corpse_set_piece_pose(int art_set, int pose, int step) {
    if (art_set < 0) art_set = 0;
    if (art_set > (int)SR_ENEMY_CORPSE_ART_SET_COUNT) art_set = 0;
    if (pose < 0) pose = 0;
    if (pose > 3) pose = 3;
    if (step < 0) step = 0;
    if (step > 11) step = 11;
    if (art_set == s_corpse_piece_art && pose == s_corpse_piece_pose &&
        step == s_corpse_piece_step) return;
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->rom) return;
    if ((uint32_t)SR_CORPSE_ART_PIECES_OFFSET + 14u > sn->cart->romSize) return;
    uint8_t *p = sn->cart->rom + SR_CORPSE_ART_PIECES_OFFSET;
    uint16_t words[4];
    uint8_t trailer[5];
    if (art_set == 0) {
        const SrCorpsePose *cfg = &s_massive_orc_poses[pose];
        const uint16_t *w = cfg->steps[step];
        if (cfg->swap_cells) {
            words[0] = w[2]; words[1] = w[3];
            words[2] = w[0]; words[3] = w[1];
        } else {
            words[0] = w[0]; words[1] = w[1];
            words[2] = w[2]; words[3] = w[3];
        }
        for (int i = 0; i < 5; i++) trailer[i] = cfg->trailer[i];
    } else {
        bool face_down = pose >= 2;
        bool swap_cells = (pose & 1) != 0;
        int lstage = s_corpse_stage_pattern[step][0];
        int rstage = s_corpse_stage_pattern[step][1];
        uint32_t base = (uint32_t)(art_set - 1) * SR_ENEMY_CORPSE_BLOCKS_PER_SET;
        uint32_t lblock = base + (face_down ? 16u : 0u) + (uint32_t)lstage * 2u;
        uint32_t rblock = base + (face_down ? 24u : 8u) + (uint32_t)rstage * 2u;
        uint16_t ltop = sr_corpse_virtual_word(lblock);
        uint16_t lbot = sr_corpse_virtual_word(lblock + 1u);
        uint16_t rtop = sr_corpse_virtual_word(rblock);
        uint16_t rbot = sr_corpse_virtual_word(rblock + 1u);
        if (swap_cells) {
            words[0] = rtop; words[1] = rbot;
            words[2] = ltop; words[3] = lbot;
        } else {
            words[0] = ltop; words[1] = lbot;
            words[2] = rtop; words[3] = rbot;
        }
        trailer[0] = 0x22u; trailer[1] = 0x0Eu; trailer[2] = 0x12u;
        trailer[3] = swap_cells ? 0x40u : 0x00u;
        trailer[4] = swap_cells ? 0x40u : 0x00u;
    }
    p[0] = 0x02u;
    for (int i = 0; i < 4; i++) {
        p[1 + 2 * i] = (uint8_t)(words[i] & 0xFFu);
        p[2 + 2 * i] = (uint8_t)(words[i] >> 8);
    }
    for (int i = 0; i < 5; i++) p[9 + i] = trailer[i];
    s_corpse_piece_art = art_set;
    s_corpse_piece_pose = pose;
    s_corpse_piece_step = step;
}

/* Select the current directional pose/step and living palette key for a
 * mapped enemy corpse. */
static void sr_corpse_select_art(uint16_t slot) {
    uint8_t *w = bus_get_wram();
    if (!w || slot >= SR_CORPSE_SLOTS || (slot & 1u) != 0u) return;
    uint8_t art_set = 0, palette_key = 0, pose_dir = 0;
    bool face_down = false;
    uint8_t variant = s_corpse_variants[slot >> 1];
    if (variant != 0u && variant <= SR_CORPSE_COUNT) {
        const SrCorpseDef *def = &s_corpse_defs[variant - 1u];
        if (def->corpse_frame != SR_CORPSE_CUSTOM_FRAME) return;
        const SrCorpseKindArt *art = sr_corpse_kind_art(def->actor_kind);
        if (!art) return;
        art_set = art->art_set;
        palette_key = art->palette_key;
        uint8_t dir = (s_corpse_dirs[slot >> 1] != 0u)
                          ? (uint8_t)((s_corpse_dirs[slot >> 1] - 1u) & 7u)
                          : (uint8_t)(sr_wram_rd16(w, 0x11B4u + slot) & 7u);
        pose_dir = s_massive_orc_dir_pose[dir];
        face_down = s_corpse_face_down[slot >> 1] != 0u;
        sr_wram_wr16(w, SR_CORPSE_META_ADDR + slot,
                     sr_corpse_encode_meta(art_set, pose_dir, face_down));
    } else {
        /* After a save-state load or process restart the native variant
         * arrays are empty; recover the art selection from the object slot. */
        if (!sr_corpse_decode_meta(
                sr_wram_rd16(w, SR_CORPSE_META_ADDR + slot),
                &art_set, &pose_dir, &face_down)) return;
        palette_key = w[0x1264u + slot];
    }
    if (sr_wram_rd16(w, SR_ACTOR_KIND_BASE + slot) != SR_CORPSE_KIND) return;
    if ((sr_wram_rd16(w, 0x1054u + slot) & 0x7FFFu) !=
        SR_CORPSE_CUSTOM_FRAME) return;
    sr_corpse_apply_bounds(w, slot);
    /* Keep the object's palette key on the living enemy palette even if the
     * frame command ran before the spawn wrapper recorded the variant. */
    sr_wram_wr16(w, 0x1264u + slot, palette_key);
    uint16_t off = sr_wram_rd16(w, 0x120Cu + slot);
    int step = (off >= 0x08u) ? (((int)off - 0x08) >> 1) : 0;
    if (step > 11) step = 11;
    int pose = pose_dir;
    if (face_down) pose += 2;
    sr_corpse_set_piece_pose(art_set, pose, step);
}

/* Per-object animation wrapper.  The field loop calls $80:ABBC every frame
 * with X = object slot; before the engine processes an animation tick,
 * select the object's directional pose/step so this frame's queued strips
 * match the facing direction. */
static void sr_corpse_anim_wrapper(void) {
    sr_corpse_select_art(g_cpu.X);
    if (gen_80ABBC) gen_80ABBC();
}

/* Actor screen projection uses quarter-pixel world coordinates but floors the
 * actor world term and camera scroll separately.  When an actor advances in
 * half-pixel steps while the camera scroll steps in whole pixels, the two
 * floors carry on different frames and the OAM position can toggle by 1px.
 *
 * Smooth only the OAM output: compute a per-slot hysteresis-corrected pixel
 * from the stock actor fields and camera, then apply that 1px-scale delta in
 * the OAM write helpers.  Actors whose world term did not change follow the
 * background floor exactly (no deadband), so idle actors track scroll in both
 * directions; only moving/animating sprites are damped.  Never modify actor
 * fields or projection branch inputs, so $80:B1DB timing/cycles and game logic
 * stay byte-identical.
 * Enabled for live play only; SMK_SPRITE_ROUND=1/0 forces it on/off. */
static int s_proj_dx;
static int s_proj_dy;
static bool s_proj_active;

static bool sr_proj_round_enabled(void) {
    static int mode = -1;
    if (mode < 0) {
        const char *ev = getenv("SMK_SPRITE_ROUND");
        if (ev && *ev) mode = atoi(ev) != 0;
        else mode = sr_live_timing_enabled();
    }
    return mode != 0;
}

static int sr_proj_floor_div4(int v) {
    return (v >= 0) ? (v >> 2) : -(((-v) + 3) >> 2);
}

static void sr_proj_begin(uint16_t slot) {
    s_proj_active = false;
    s_proj_dx = 0;
    s_proj_dy = 0;
    if (!sr_proj_round_enabled()) return;
    uint8_t *w = bus_get_wram();
    Snes *sn = snesrecomp_get_snes();
    if (!w || !sn || !sn->cart || !sn->cart->rom) return;
    if (slot >= 0x58u || (slot & 1u) != 0u) return;
    uint16_t tr = sr_wram_rd16(w, 0x3F5Cu + slot);
    if (tr == 0u) return;
    uint8_t tbank = (tr & 0x8000u) ? 0x9Cu : 0x9Bu;
    uint32_t toff = ((uint32_t)(tbank & 0x7Fu) << 15) |
                    (uint32_t)(tr & 0x7FFFu);
    if (toff + 2u > sn->cart->romSize) return;
    int xoff = sn->cart->rom[toff];
    int yoff = sn->cart->rom[toff + 1u];
    uint16_t xraw = sr_wram_rd16(w, 0x0E44u + slot);
    uint16_t x2raw = sr_wram_rd16(w, 0x0E9Cu + slot);
    uint16_t yraw = sr_wram_rd16(w, 0x0F4Cu + slot);
    uint16_t zraw = sr_wram_rd16(w, 0x0EF4u + slot);
    int camx = (int)(sr_wram_rd16(w, 0x0CE0u) >> 2);
    int camy = (int)(sr_wram_rd16(w, 0x0CE2u) >> 2);
    int wh = 0x0600 + (int)x2raw - (int)xraw - 2 * xoff;
    int wv = 0x0C00 - (int)yraw - (int)zraw - 2 * yoff;
    int qx = wh - (camx << 2);
    int qy = wv - (camy << 2);
    int base_x = sr_proj_floor_div4(qx);
    int base_y = sr_proj_floor_div4(qy);
    if (base_x < -256 || base_x > 600 || base_y < -256 || base_y > 400)
        return;
    unsigned idx = (unsigned)slot >> 1;
    static int16_t s_px[44], s_py[44];
    static int16_t s_pwx[44], s_pwy[44];
    static uint8_t s_valid[44];
    int px, py;
    bool same_world_x = (s_valid[idx] & 4u) && (s_pwx[idx] == (int16_t)wh);
    bool same_world_y = (s_valid[idx] & 8u) && (s_pwy[idx] == (int16_t)wv);
    if (!(s_valid[idx] & 1u) || same_world_x) px = base_x;
    else {
        px = s_px[idx];
        int diff = qx - (px << 2);
        if (diff > 3) px = (base_x > px + 1) ? base_x : px + 1;
        else if (diff < -3) px = (base_x < px - 1) ? base_x : px - 1;
    }
    if (!(s_valid[idx] & 2u) || same_world_y) py = base_y;
    else {
        py = s_py[idx];
        int diff = qy - (py << 2);
        if (diff > 3) py = (base_y > py + 1) ? base_y : py + 1;
        else if (diff < -3) py = (base_y < py - 1) ? base_y : py - 1;
    }
    s_valid[idx] |= 0x0Fu;
    s_px[idx] = (int16_t)px;
    s_py[idx] = (int16_t)py;
    s_pwx[idx] = (int16_t)wh;
    s_pwy[idx] = (int16_t)wv;
    s_proj_dx = px - base_x;
    s_proj_dy = py - base_y;
    s_proj_active = true;
}

/* Per-object projection/OAM wrapper.  $80:B1DB is called from the sprite
 * projection loop with Y = object slot; select the pose before it reads the
 * piece-list trailer and builds OAM entries, so multiple corpses at different
 * directions keep their own grid orientation/flip flags. */
static void sr_corpse_project_wrapper(void) {
    uint16_t actor_slot = g_cpu.Y;
    sr_corpse_select_art(actor_slot);
    sr_proj_begin(actor_slot);
    if (gen_80B1DB) gen_80B1DB();
    s_proj_active = false;
}

/* Tile-block upload wrapper for $81:A914.  The original routine drains the
 * per-frame 64-byte block queue at $16F0/$1770/$1670 through DMA channel 1.
 * Generated corpse blocks use the two virtual source bank ranges; substitute
 * their bytes from s_enemy_corpse_tiles and write the same VRAM words
 * directly.  All other queued blocks are copied from ROM exactly as before. */
static void sr_corpse_tile_upload_wrapper(void) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    if (sr_wram_rd16(w, 0x157Eu) == 0) return;
    uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
    uint16_t index = sr_wram_rd16(w, (uint32_t)((dp + 0x82u) & 0xFFFFu));
    if (index & 0x8000u) return;
    const uint32_t virtual_total =
        SR_ENEMY_CORPSE_ART_SET_COUNT * SR_ENEMY_CORPSE_BLOCKS_PER_SET;
    for (int i = (int)index; i >= 0; i -= 2) {
        uint16_t src = sr_wram_rd16(w, 0x16F0u + (uint32_t)i);
        uint16_t dst = sr_wram_rd16(w, 0x1770u + (uint32_t)i);
        uint8_t bank = w[0x1670u + (uint32_t)i];
        bus_write8(0, 0x2115, 0x80);
        bus_write8(0, 0x2116, (uint8_t)(dst & 0xFFu));
        bus_write8(0, 0x2117, (uint8_t)(dst >> 8));
        uint32_t block = (uint32_t)(src & 0xFFC0u) >> 6;
        int32_t data_index = -1;
        for (uint32_t r = 0; r < SR_ENEMY_CORPSE_VIRTUAL_RANGE_COUNT; r++) {
            if (bank == s_enemy_corpse_virtual_bank[r] &&
                block >= s_enemy_corpse_virtual_base[r] &&
                block < s_enemy_corpse_virtual_base[r] +
                            s_enemy_corpse_virtual_count[r]) {
                data_index = (int32_t)(s_enemy_corpse_virtual_start[r] +
                                       block - s_enemy_corpse_virtual_base[r]);
                break;
            }
        }
        if (data_index >= 0 && (uint32_t)data_index < virtual_total) {
            const uint8_t *data = s_enemy_corpse_tiles +
                                  (uint32_t)data_index * 64u;
            for (uint32_t j = 0; j < 64u; j++) {
                bus_write8(0, (j & 1u) ? 0x2119 : 0x2118, data[j]);
            }
        } else {
            for (uint32_t j = 0; j < 64u; j++) {
                uint8_t byte = bus_read8(bank, (uint16_t)(src + j));
                bus_write8(0, (j & 1u) ? 0x2119 : 0x2118, byte);
            }
        }
    }
    sr_wram_wr16(w, (uint32_t)((dp + 0x82u) & 0xFFFFu), 0xFFFEu);
    bus_write8(0, 0x420B, 0);
}

/* Slimey Toxic Wastes (actor kind $69) normally reject all damage: their
 * scripts set actor flag word $1474 to $0140, omitting the $2000 hurtable
 * bit checked by the shared damage routine at $808691.  Only spell damage
 * (Powerball, Summon Spirit, and their companion cast variants) may hurt
 * them.  A spell kill temporarily hides the slime and respawns it after a
 * delay; the Green Bottle still sets the record's bit $80 collection path,
 * which permanently removes the slime. */
static void sr_damage_wrapper(void) {
    uint8_t *w = bus_get_wram();
    uint16_t actor = g_cpu.X;
    bool slime_target = (w && actor < 0x58u &&
                         sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) == SR_SLIME_KIND &&
                         sr_actor_active(w, actor) && !sr_find_respawn(actor));
    bool spell_damage = slime_target && sr_spell_damage_context(w);
    bool patched_flags = false;
    bool cleared_target_bit = false;
    uint16_t actor_flags = 0;
    uint16_t rec = 0;
    uint8_t health_before = 0;
    uint16_t hit_result_before = 0;
    uint32_t hit_result_off = (uint32_t)((g_cpu.DP + 0x00B4u) & 0xFFFFu);

    if (slime_target) {
        actor_flags = sr_wram_rd16(w, SR_ACTOR_FLAGS_BASE + actor);
        if (spell_damage) {
            if ((actor_flags & SR_SLIME_HURTABLE_FLAG) == 0) {
                sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor,
                             (uint16_t)(actor_flags | SR_SLIME_HURTABLE_FLAG));
                patched_flags = true;
            }
            rec = sr_wram_rd16(w, SR_ACTOR_RECORD_BASE + actor);
            if (rec != 0 && (uint32_t)rec + 2u < 0x20000u) {
                health_before = w[rec + 2u];
            }
            hit_result_before = sr_wram_rd16(w, hit_result_off);
        } else if (actor_flags & 0x8000u) {
            /* Weapon/other damage is rejected without the "no effect" UI. */
            sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor,
                         (uint16_t)(actor_flags & ~0x8000u));
            cleared_target_bit = true;
        }
    }

    if (vm_fn_808691) vm_fn_808691();

    if (w && cleared_target_bit) {
        sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor, actor_flags);
    }
    if (w && spell_damage) {
        uint16_t hit_result_after = sr_wram_rd16(w, hit_result_off);
        bool killed = (hit_result_after == 0xFFFFu &&
                       hit_result_before != 0xFFFFu);
        if (rec != 0 && (uint32_t)rec + 2u < 0x20000u) {
            killed = killed && (w[rec + 2u] == 0u);
        }
        if (patched_flags) {
            sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor, actor_flags);
        }
        if (killed) sr_hide_slime(w, actor, health_before);
    } else if (w && patched_flags) {
        sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor, actor_flags);
    }
}

/* Firearms skill damage bonus: +5% of the weapon's base damage per raw
 * Firearms skill level.  $80:8860 loads the firing character's Firearms byte
 * ($7E:3C01) into DP $AB and the weapon damage into DP $A5 just before the
 * shared attack setup calls $80:8A43 (which clamps the accuracy bonus to
 * max(skill - 2, 0)) and then $80:8904.  Boost $A5 here only for the ranged
 * weapon classes handled by $80:8904 (0/1/2/3 and 6), before the game rolls
 * 1..damage and subtracts armor.  Rounded to the nearest whole damage point.
 * BALANCE KNOB: change SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL below to retune;
 * the formula, rounding rule, scope, examples, and test steps are recorded in
 * docs/BALANCE_TUNING.md. */
#define SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL 5u  /* percent of base damage per raw skill level */
static void sr_firearms_damage_wrapper(void) {
    uint8_t *w = bus_get_wram();
    if (w) {
        uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
        uint16_t cls = sr_wram_rd16(w, (uint32_t)((dp + 0xA2u) & 0xFFFFu));
        if (cls < 4u || cls == 6u) {
            uint16_t skill = sr_wram_rd16(w, (uint32_t)((dp + 0xABu) & 0xFFFFu));
            uint16_t damage = sr_wram_rd16(w, (uint32_t)((dp + 0xA5u) & 0xFFFFu));
            if (skill && damage) {
                uint32_t scaled = (uint32_t)damage *
                    (100u + (uint32_t)skill *
                     SR_FIREARMS_DAMAGE_PERCENT_PER_LEVEL);
                uint32_t boosted = (scaled + 50u) / 100u;
                if (boosted > 0xFFFFu) boosted = 0xFFFFu;
                if (boosted != damage)
                    sr_wram_wr16(w, (uint32_t)((dp + 0xA5u) & 0xFFFFu),
                                 (uint16_t)boosted);
            }
        }
    }
    gen_808A43();
}

static void sr_spell_target_wrapper(void) {
    uint8_t *w = bus_get_wram();
    uint16_t dp = (uint16_t)(g_cpu.DP & 0xFFFFu);
    uint16_t actor = 0;
    uint16_t old_flags = 0;
    bool patched = false;

    if (w) {
        actor = sr_wram_rd16(w, (uint32_t)((dp + 2u) & 0xFFFFu));
        if (actor < 0x58u &&
            sr_wram_rd16(w, SR_ACTOR_KIND_BASE + actor) == SR_SLIME_KIND &&
            sr_actor_active(w, actor)) {
            old_flags = sr_wram_rd16(w, SR_ACTOR_FLAGS_BASE + actor);
            if ((old_flags & SR_SLIME_SPELL_TARGET_FLAG) == 0) {
                sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor,
                             (uint16_t)(old_flags | SR_SLIME_SPELL_TARGET_FLAG));
                patched = true;
            }
        }
    }

    if (gen_808CCF) gen_808CCF();

    if (w && patched) {
        sr_wram_wr16(w, SR_ACTOR_FLAGS_BASE + actor, old_flags);
    }
}

/* Install the custom corpse artwork into the loaded ROM image only.  This
 * replaces kind $0099 frame 1's 208-byte animated record with our custom
 * frame (stock death animation per direction + shared piece-list slot) plus
 * the hand-authored Massive Orc tile blocks.  Generated enemy art lives in
 * s_enemy_corpse_tiles and is served by the virtual tile-upload wrapper, so
 * no additional ROM space is consumed.  Stock frames 0 and 2 and the $00A1
 * damage-number object remain untouched. */
static void sr_corpse_art_install(void) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->cart || !sn->cart->rom) return;
    uint8_t *rom = sn->cart->rom;
    uint32_t size = sn->cart->romSize;
#define SR_ROM_PATCH(dst, src, len)                                           \
    do {                                                                      \
        if ((uint32_t)(dst) + (uint32_t)(len) <= size)                       \
            memcpy(rom + (dst), (src), (len));                                \
    } while (0)
    SR_ROM_PATCH(SR_CORPSE_ART_FRAME_OFFSET,
                 s_massive_orc_corpse_frame, sizeof(s_massive_orc_corpse_frame));
    SR_ROM_PATCH(SR_CORPSE_ART_PIECES_OFFSET,
                 s_massive_orc_corpse_pieces, sizeof(s_massive_orc_corpse_pieces));
    for (uint32_t i = 0; i < SR_CORPSE_ART_BLOCK_COUNT; i++) {
        SR_ROM_PATCH(s_massive_orc_corpse_block_offsets[i],
                     s_massive_orc_corpse_tiles + i * 64u, 64u);
    }
#undef SR_ROM_PATCH
    s_corpse_piece_art = -1;
    s_corpse_piece_pose = -1;
    s_corpse_piece_step = -1;
}

void sr_native_register(void) {
    sr_corpse_art_install();
    if (sr_full_speed_enabled()) recomp_set_cpu_speed(2, 1);
    /* The call-graph pruner excludes the boot/main-thread chain and the
     * force-pruned poll/boot wait loops because genuine-CPU timing in the
     * hybrid shifts their phase. The native scheduler suspends/resumes them
     * correctly, so register them here alongside the lifted spine. */
    func_table_register(0x80A0B6u, gen_80A0B6);
    func_table_register(0x80A0DFu, gen_80A0DF);
    func_table_register(0x80A0EBu, gen_80A0EB);
    func_table_register(0x80A113u, gen_80A113);
    func_table_register(0x81E77Du, gen_81E77D);
    func_table_register(0x81F1EAu, gen_81F1EA);
    func_table_register(0x81D651u, gen_81D651);
    func_table_register(0x80960Bu, gen_80960B);
    func_table_register(0x81B19Fu, sr_81b19f_wrapper);
    func_table_register(0x81B33Bu, sr_81b33b_wrapper);
    func_table_register(0x81B346u, sr_81b346_wrapper);
    func_table_register(0x81B379u, sr_81b379_wrapper);
    func_table_register(0x81B385u, sr_81b385_wrapper);
    if (gen_resume_register_all) gen_resume_register_all();
    if (vm_register_all) vm_register_all();
    if (vm_resume_register_all) vm_resume_register_all();
    if (vm_fn_808691) func_table_register(0x808691u, sr_damage_wrapper);
    func_table_register(0x808A43u, sr_firearms_damage_wrapper);
    if (gen_8088EB) func_table_register(0x8088EBu, sr_gun_sound_wrapper);
    if (gen_808CCF) func_table_register(0x808CCFu, sr_spell_target_wrapper);
    if (gen_80A7C2) func_table_register(0x80A7C2u, sr_corpse_spawn_wrapper);
    if (gen_80D12C) func_table_register(0x80D12Cu, sr_corpse_frame_wrapper);
    if (gen_80ABBC) func_table_register(0x80ABBCu, sr_corpse_anim_wrapper);
    if (gen_80B1DB) func_table_register(0x80B1DBu, sr_corpse_project_wrapper);
    func_table_register(0x81A914u, sr_corpse_tile_upload_wrapper);
    if (sr_mouse_register) sr_mouse_register();
}

void sr_native_boot(void) {
    sr_corpse_art_install();
    /* Match the post-reset opcode state just before the reset vector runs.
     * The genuine CPU reset path consumes 54 master cycles (reset sequence +
     * reset-vector fetch) before entering the reset handler; keep PPU/APU phase
     * identical to snes_runFrame. */
    s_startup_intro_skip = true;
    s_game_menu_seen = false;
    recomp_tick(54);
    g_cpu.S = 0x01FD;
    recomp_native_set_pc(0x00E34Cu);
}

/* Live-only action-menu helpers called by the patched generated code. */
static bool s_action_talk_prompt;
static bool s_action_give_prompt;
static bool s_action_use_prompt;

uint16_t sr_action_talk_r_hotkey(void) {
    if (platform_is_headless()) return 0x0000u;
    s_action_talk_prompt = true;
    return 0x0010u; /* SNES R */
}

uint16_t sr_action_give_r_hotkey(void) {
    if (platform_is_headless()) return 0x0000u;
    s_action_give_prompt = true;
    return 0x0010u; /* SNES R */
}

uint16_t sr_action_use_r_hotkey(void) {
    if (platform_is_headless()) return 0x0000u;
    s_action_use_prompt = true;
    return 0x0010u; /* SNES R */
}

uint16_t sr_action_r_actions_mask(void) {
    return platform_is_headless() ? 0x0610u : 0x0612u; /* include Talk ($0002) live */
}

bool sr_action_use_talk_branch(uint16_t accepted) {
    /* Direct R on a talkable object must take the same dialog branch as
     * choosing Talk from the B menu.  Keep headless runs on the original
     * shortcut behaviour. */
    return !platform_is_headless() && (accepted & 0x0002u) != 0;
}

void sr_action_menu_text_hook(void) {
    if (platform_is_headless()) return;
    uint8_t *w = bus_get_wram();
    if (!w) return;
    /* Action-menu rows are the only decoded texts that are exactly "Talk",
     * "Give" or "Use".  Door Open/Close bake the R glyph sequence (space +
     * $08 $07 $10 $11) into their text; append the same sequence here.
     * Consume each flag so notices/dialogue menus do not advertise an
     * inactive R hotkey. */
    static const uint8_t suffix[] = { 0x20, 0x08, 0x07, 0x10, 0x11, 0x00 };
    bool talk = s_action_talk_prompt && w[0x21A0] == 'T' && w[0x21A1] == 'a' &&
                w[0x21A2] == 'l' && w[0x21A3] == 'k' && w[0x21A4] == 0;
    bool give = s_action_give_prompt && w[0x21A0] == 'G' && w[0x21A1] == 'i' &&
                w[0x21A2] == 'v' && w[0x21A3] == 'e' && w[0x21A4] == 0;
    bool use  = s_action_use_prompt && w[0x21A0] == 'U' && w[0x21A1] == 's' &&
                w[0x21A2] == 'e' && w[0x21A3] == 0;
    if (!talk && !give && !use) return;
    if (talk) {
        memcpy(&w[0x21A4], suffix, sizeof(suffix));
        s_action_talk_prompt = false;
    } else if (give) {
        memcpy(&w[0x21A4], suffix, sizeof(suffix));
        s_action_give_prompt = false;
    } else {
        memcpy(&w[0x21A3], suffix, sizeof(suffix));
        s_action_use_prompt = false;
    }
}

/* Wide View OAM helpers called by the patched generated actor emitters. */
bool sr_wide_enabled(void) {
    return snesrecomp_wide_view_enabled();
}

uint16_t sr_wide_x_cull_limit(void) {
    return sr_wide_enabled() ? 0x0130u : 0x00F8u;
}

uint16_t sr_wide_x_neg_limit(void) {
    return sr_wide_enabled() ? 0xFFC0u : 0xFFF8u;
}

bool sr_wide_x_neg_ok(uint16_t x) {
    return sr_wide_enabled() && x >= 0xFFC0u;
}

static void sr_wide_oam_store_x_common(uint32_t byte_addr, uint16_t native_x) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    // Match the single bus-success tick of the original generated STA.
    recomp_tick_access(byte_addr);
    uint32_t off = byte_addr & 0x1FFFFu;
    if (off < 0x3CE4u || off >= 0x3CE4u + 0x200u) return;
    uint32_t sprite = (off - 0x3CE4u) >> 2;
    uint32_t high_off = 0x3EE4u + (sprite >> 2);
    uint8_t x_bit = (uint8_t)(1u << ((sprite & 3u) * 2u));
    int adjusted_x = (int)(int16_t)native_x +
                     (s_proj_active ? s_proj_dx : 0);

    if (!sr_wide_enabled()) {
        // Preserve native OAM bytes and high-table state exactly; the game's
        // $80B726 path sets legacy negative-X high bits itself.
        w[off] = (uint8_t)(adjusted_x & 0xFF);
        return;
    }

    int logical = adjusted_x + 48;
    if (logical < -16 || logical >= 352) return;
    uint16_t raw;
    if (logical < 0)
        raw = (uint16_t)(logical + 512);          /* negative left focus -16..-1 */
    else if (logical < 48)
        raw = (uint16_t)(256 + logical);          /* extra left 0..47 */
    else if (logical < 304)
        raw = (uint16_t)(logical - 48);           /* centered native X 0..255 */
    else
        raw = (uint16_t)logical;                  /* extra right 304..351 */
    w[off] = (uint8_t)(raw & 0xFFu);
    if (raw & 0x100u)
        w[high_off] |= x_bit;
    else
        w[high_off] &= (uint8_t)~x_bit;
}

/* Write an actor sprite X byte.  Native mode stores the original byte; Wide
 * View shifts native screen X by +48 to the centered logical viewport and
 * encodes the 9-bit OAM X in the software high-table (X msb per sprite). */
void sr_wide_oam_store_x(uint32_t byte_addr, uint16_t native_x) {
    sr_wide_oam_store_x_common(byte_addr, native_x);
}

/* B726 path: read the full signed 16-bit native screen X from direct page
 * without adding extra generated bus-read ticks (original code wrote low byte
 * only). */
void sr_wide_oam_store_x_dp(uint32_t byte_addr, uint16_t dp_addr) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    uint32_t a = dp_addr & 0x1FFFFu;
    uint16_t native_x = (uint16_t)(w[a] | (w[(a + 1u) & 0x1FFFFu] << 8));
    sr_wide_oam_store_x_common(byte_addr, native_x);
}

/* B726 OAM Y byte emitter: same bus tick and byte store as the original STA,
 * with the optional live projection-smoothing delta applied. */
void sr_wide_oam_store_y(uint32_t byte_addr, uint16_t native_y) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    int adjusted_y = (int)(native_y & 0xFFu) +
                     (s_proj_active ? s_proj_dy : 0);
    recomp_tick_access(byte_addr);
    uint32_t off = byte_addr & 0x1FFFFu;
    if (off < 0x3CE4u || off >= 0x3CE4u + 0x200u) return;
    w[off] = (uint8_t)(adjusted_y & 0xFF);
}

static bool sr_valid_nmi_handler(uint32_t target) {
    uint8_t bank = (uint8_t)(target >> 16);
    uint16_t addr = (uint16_t)target;
    /* Native handlers live in the LoROM fast-mirror banks ($80-$9F) above
     * $8000.  A corrupted pointer (e.g. from a stale stream/UI transition or
     * interrupted scratch write) otherwise reaches func_table_call and aborts
     * the process. */
    return bank >= 0x80u && bank <= 0x9Fu && addr >= 0x8000u;
}

void sr_native_nmi(void) {
    uint8_t *w = bus_get_wram();
    if (w) {
        uint32_t handler = (uint32_t)w[0x006Eu] |
                           ((uint32_t)w[0x006Fu] << 8) |
                           ((uint32_t)w[0x0070u] << 16);
        if (!sr_valid_nmi_handler(handler)) {
            SR_LOG_WARN("sr: invalid NMI handler $%06X; restoring $80C122",
                        handler);
            w[0x006Eu] = 0x22u;
            w[0x006Fu] = 0xC1u;
            w[0x0070u] = 0x80u;
        }
    }
    if (w) sr_assault_auto_tick(w);
    if (w) sr_bulletproof_stock_tick(w);
    if (w) sr_corpse_tick(w);
    sr_slime_respawn_tick();
    recomp_native_set_pc(0x00C0E2u);
}
