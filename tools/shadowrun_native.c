/* Shadowrun-native reset/NMI glue for the CPU-free frame driver. */
#include <snesrecomp/snesrecomp.h>
#include <snesrecomp/platform.h>
#include <snesrecomp/func_table.h>
#include <snesrecomp/bus.h>
#include <snesrecomp/cpu_ops.h>
#include "snes.h"
#include <stdlib.h>
#include <string.h>

extern Snes *snesrecomp_get_snes(void);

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

/* Slimey Toxic Wastes (actor kind $69) normally reject all damage: their
 * scripts set actor flag word $1474 to $0140, which omits the "can be hurt"
 * bit $2000 checked by the shared damage routine at $808691.  The Green
 * Bottle/Toxic Dissolver instead marks the slime's per-type state record
 * ($13C4 -> record, byte +1 bit $80), which its script notices and uses to
 * run the removal path.  Let damage through for slimes and, once its health
 * byte (record +2) reaches zero, apply the same collected/dead marker so the
 * slime's own script removes it. */
static void sr_damage_wrapper(void) {
    static const uint32_t kActorKindBase = 0x3F04u;
    static const uint32_t kActorFlagsBase = 0x1474u;
    static const uint32_t kActorRecordBase = 0x13C4u;
    static const uint32_t kHitResultOffset = 0x00B4u;
    static const uint16_t kSlimeKind = 0x0069u;
    static const uint16_t kDamageableFlag = 0x2000u;
    static const uint8_t kCollectedBit = 0x80u;

    uint8_t *w = bus_get_wram();
    uint16_t actor = g_cpu.X;
    bool slime = false;
    bool patched_flags = false;
    uint16_t actor_flags = 0;
    uint16_t rec = 0;
    uint8_t health_before = 0;
    uint16_t hit_result_before = 0;
    uint32_t hit_result_off = (uint32_t)((g_cpu.DP + kHitResultOffset) & 0xFFFFu);

    if (w && actor < 0x58u &&
        sr_wram_rd16(w, kActorKindBase + actor) == kSlimeKind) {
        slime = true;
        actor_flags = sr_wram_rd16(w, kActorFlagsBase + actor);
        if ((actor_flags & kDamageableFlag) == 0) {
            sr_wram_wr16(w, kActorFlagsBase + actor,
                         (uint16_t)(actor_flags | kDamageableFlag));
            patched_flags = true;
        }
        rec = sr_wram_rd16(w, kActorRecordBase + actor);
        if (rec != 0 && (uint32_t)rec + 2u < 0x20000u) {
            health_before = w[rec + 2u];
        }
        hit_result_before = sr_wram_rd16(w, hit_result_off);
    }

    if (vm_fn_808691) vm_fn_808691();

    if (w && slime) {
        if (patched_flags) {
            sr_wram_wr16(w, kActorFlagsBase + actor, actor_flags);
        }
        if (rec != 0 && (uint32_t)rec + 2u < 0x20000u) {
            uint8_t health_after = w[rec + 2u];
            uint16_t hit_result_after = sr_wram_rd16(w, hit_result_off);
            bool killed = (health_after == 0u) &&
                          (health_before != 0u ||
                           (hit_result_after == 0xFFFFu &&
                            hit_result_before != 0xFFFFu));
            if (killed) {
                w[rec + 1u] |= kCollectedBit;
            }
        }
    }
}

void sr_native_register(void) {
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
    if (sr_mouse_register) sr_mouse_register();
}

void sr_native_boot(void) {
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

    if (!sr_wide_enabled()) {
        // Preserve native OAM bytes and high-table state exactly; the game's
        // $80B726 path sets legacy negative-X high bits itself.
        w[off] = (uint8_t)(native_x & 0xFFu);
        return;
    }

    int logical = (int)(int16_t)native_x + 48;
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

void sr_native_nmi(void) {
    recomp_native_set_pc(0x00C0E2u);
}
