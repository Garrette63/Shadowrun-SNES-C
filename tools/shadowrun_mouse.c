/*
 * Shadowrun native mouse controls.
 *
 * The SNES game has no SNES Mouse support; its targeting cursor is driven by
 * the pad.  This layer keeps the cursor active during field gameplay, steers
 * it with the host mouse, feeds the hand/interact or weapon cursor mode, and
 * lets the D-pad move Jake independently by writing his velocity words while
 * hiding the pad from the game's cursor mover.
 *
 * WRAM layout used by the game (offsets in the $7E bank):
 *   $01E6/$01EA  latched/newly-pressed joypad (bit 15 = B ... bit 0 = R)
 *   $01F0/$01F2  cursor X/Y, 8.8 fixed point (high byte = screen pixel)
 *   $01F4        cursor mode: 0 none, $FFFF hand, $FFFE weapon, $FFFD magic
 *   $01F6/$01FA  target kind/object slot under the glove (negative: none)
 *   $0200/$0202  cursor reference origin for the active mode
 *   $0204        cursor tile DMA request ($FFFF/$FFFE/$FFFD)
 *   $1D79/$1D7B  weapon/magic targeting flags
 *   $3BFC        Jake's Magic attribute byte (>= 1 unlocks magic)
 *   $0CDE       player actor index; X/Y velocity words live at
 *                $0D3C+index and $0D94+index
 */
#include <stdbool.h>
#include <stdint.h>
#include <SDL.h>
#include "snesrecomp/bus.h"
#include "snesrecomp/snesrecomp.h"
#include "snesrecomp/func_table.h"
#include "snesrecomp/input.h"
#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/platform.h"
#include "shadowrun_item_icons.h"

extern void gen_80DFDE(void);
extern void gen_80BE3D(void);
extern void gen_80BC8E(void);
extern void gen_80DF35(void);
extern void gen_80DE91(void);
extern void gen_80A912(void);
extern void gen_80C03B(void);
extern void gen_808D0B(void);
extern void gen_809BC3(void);
extern void gen_80C6F4(void);
extern void gen_80C6F9(void);
extern bool sr_game_menu_loop_active(void);
extern void gen_81AC79(void);
extern void gen_81AC6B(void);
extern void gen_81AC85(void);
extern void gen_81AC7F(void);
extern void snesrecomp_write_vram(uint16_t word_addr, uint16_t value);

static uint64_t s_frame;
static uint64_t s_last_gameplay_frame;
static bool     s_have_gameplay_frame;
static bool     s_weapon_mode;
static bool     s_magic_mode;
static bool     s_was_moving;
static bool     s_weapon_anim_pending;
static bool     s_magic_anim_pending;
static bool     s_idle_anim_pending;
static uint16_t s_weapon_anim_value;
static bool     s_suppress_left;
static bool     s_direct_pickup_latched;
static int      s_direct_pickup_hold;
static bool     s_was_enabled;
static uint16_t s_move_bits;
static int      s_menu_wheel_queue;
static int      s_menu_wheel_hold;
static int      s_menu_wheel_gap;
static uint16_t s_menu_wheel_btn;
static int      s_menu_select_hold;
static int      s_menu_select_gap;
static int      s_menu_back_hold;
static int      s_menu_back_gap;
static bool     s_menu_left_latched;
static bool     s_prev_game_menu_loop;
static bool     s_menu_hover_valid;
static int      s_menu_hover_row;
static uint32_t s_menu_hover_key;
static int      s_cast_queue;
static int      s_cast_gap;
static bool     s_start_menu_seen;
static bool     s_intro_prev_enter;
static bool     s_skip_prev_enter;
static int      s_intro_skip_hold;
static int      s_target_cancel_hold;
static int      s_target_restore_hold;
static int      s_spell_cancel_hold;
static int      s_spell_cancel_btn_hold;
static uint16_t s_target_item_kind;
static int      s_wide_cursor_x = 176;
static int      s_wide_cursor_y = 112;
static bool     s_script_targeting;
static uint64_t s_script_target_frame;
static bool     s_mouse_magic_menu_req;
static uint64_t s_mouse_magic_menu_frame;
static bool     s_corpse_hover_suppressed;
static bool     s_in_target_scan;
static bool     s_skip_target_label_text;
extern void gen_80E658(void);
extern void gen_80ECB4(void);
extern void gen_80FA08(void);
extern void gen_80F92D(void);
extern void gen_80FE33(void);

static uint16_t wread16(const uint8_t *w, uint32_t a) {
    return (uint16_t)(w[a] | ((uint16_t)w[a + 1] << 8));
}

/* $01F4 is only a live cursor when it holds one of the three cursor modes;
 * outside field play the address can contain untouched garbage (e.g. $5555),
 * which must not keep the mouse layer in "gameplay" mode over menus. */
static bool cursor_mode_active(uint16_t mode) {
    return mode == 0xFFFFu || mode == 0xFFFEu || mode == 0xFFFDu;
}

/* Item use and give enter a scripted target-choice state.  The game reuses the
 * hand cursor ($01F4=$FFFF), but the field input script is suspended and
 * $1DC3 is set while the script waits for a target.  Treat that as active
 * targeting rather than as a dialogue/menu, so the host mouse can move the
 * cursor and confirm the object. */
static uint16_t target_item_kind(const uint8_t *w);

static void wwrite16(uint8_t *w, uint32_t a, uint16_t v);

static bool item_target_prompt_active(const uint8_t *w) {
    /* The scripted "Use on:" prompt is a 3-row, 7-column window and the
     * "Give to:" prompt is a 3-row, 8-column window; both are fixed at the
     * bottom-left (screen tile position $05C4).  A plain target label can also
     * be 7x3 (e.g. "Scalpel"), but target labels are right-aligned on tile row
     * 23 ending at column 30 (left column varies with the measured width) and
     * must not activate item targeting. */
    for (int i = 0; i < 16; i++) {
        uint16_t active = wread16(w, 0x0242u + (uint32_t)(i * 2));
        if (active != 0xFFFFu) continue;
        uint16_t columns = wread16(w, 0x2020u + (uint32_t)(i * 2));
        if (columns != 7 && columns != 8) continue;
        if (wread16(w, 0x2040u + (uint32_t)(i * 2)) != 3) continue;
        if (wread16(w, 0x2000u + (uint32_t)(i * 2)) == 0x05C4u) return true;
    }
    return false;
}

/* The target name box sits in the bottom-right label area used by the glove
 * target scanner (row 23, right-aligned to column 30, 3 rows high). */
static bool is_target_label_window(const uint8_t *w, int i) {
    if (!w || i < 0 || i >= 16) return false;
    uint32_t off = (uint32_t)(i * 2);
    if (wread16(w, 0x0242u + off) != 0xFFFFu) return false;
    if (wread16(w, 0x2040u + off) != 3) return false;
    /* Target-name labels are green (palette bit $0800); do not close other
     * right-aligned 3-row notices that happen to use the same edge. */
    if ((wread16(w, 0x2180u + off) & 0x0800u) == 0) return false;
    uint16_t map = wread16(w, 0x2000u + off);
    uint16_t cols = wread16(w, 0x2020u + off);
    if (cols < 3 || cols > 29) return false;
    uint16_t tile = (uint16_t)(map >> 1);
    int tx = (int)(tile & 31u);
    int ty = (int)(tile >> 5);
    return ty == 23 && tx >= 1 && tx + (int)cols == 30;
}

/* When a scripted target choice is cancelled, the normal $80BC8E out-of-range
 * path can be bypassed before it runs $80BE2B, leaving this window record
 * active after the prompt closes.  Close any leftover label records and restore
 * the window allocator's high-water handle so later windows reuse the freed slot. */
static void release_target_label_windows(uint8_t *w) {
    bool changed = false;
    for (int i = 0; i < 16; i++) {
        if (!is_target_label_window(w, i)) continue;
        wwrite16(w, 0x0242u + (uint32_t)(i * 2), 0x0000u);
        changed = true;
    }
    if (!changed) return;
    int highest = -1;
    for (int i = 15; i >= 0; i--) {
        if (wread16(w, 0x0242u + (uint32_t)(i * 2)) == 0xFFFFu) {
            highest = i;
            break;
        }
    }
    /* $0220 is the highest active window handle; when no window is active it
     * uses $FFFE so the next open increments to handle 0. */
    wwrite16(w, 0x0220u, highest < 0 ? 0xFFFEu : (uint16_t)(highest * 2));
}

/* Cleanly close target-name windows through the game's own $80FA08 routine.
 * Merely clearing the active record leaves the already-uploaded BG2 tilemap
 * (and Wide View's native copy) showing the old label at the non-wide position;
 * $80FA08 also frees the text allocator and $81AD4E rebuilds/uploads the BG2
 * window tilemap without the closed label. */
static void close_target_label_windows_game(uint8_t *w) {
    for (int pass = 0; pass < 16; pass++) {
        int highest = -1;
        for (int i = 15; i >= 0; i--) {
            if (is_target_label_window(w, i)) {
                highest = i;
                break;
            }
        }
        if (highest < 0) break;
        wwrite16(w, 0x0000u, (uint16_t)(highest * 2));
        gen_80FA08();
    }
}

/* Return the context-menu action bits the field input handler would use for
 * a target object ($80:BF1B/$80:BFCB): walk the object's script chain through
 * $038E until the non-negative $0BBE action word, then mask the recognized
 * menu bits ($67F2).  Zero means B has no context option to offer. */
static uint16_t target_context_action_mask(const uint8_t *w, uint16_t target) {
    if (!w || target >= 0x58u || (target & 1u)) return 0;
    uint16_t x = wread16(w, 0x136Cu + target);
    if (x & 0x8000u) return 0;
    for (int guard = 0; guard < 32; guard++) {
        if (x >= 0x58u) return 0;
        uint16_t events = wread16(w, 0x0BBEu + x);
        if ((events & 0x8000u) == 0)
            return (uint16_t)(events & 0x67F2u);
        uint16_t next = wread16(w, 0x038Eu + x);
        if (next >= 0x58u || next == x || (next & 0x8000u)) return 0;
        x = next;
    }
    return 0;
}

/* Corpse targets (kind $0099, shown as "body") keep their target-name label
 * even after their script has ended and they have no context options.  Hide
 * that mouse-over info in hand mode while leaving the target words intact so
 * the scanner does not rebuild the label every frame. */
static bool target_is_optionless_corpse(const uint8_t *w) {
    if (!w) return false;
    if (wread16(w, 0x01F6u) != 0x0099u) return false;
    uint16_t target = wread16(w, 0x01FAu);
    if (target >= 0x58u || (target & 1u)) return false;
    if (wread16(w, 0x3F04u + target) != 0x0099u) return false;
    return target_context_action_mask(w, target) == 0;
}

static void suppress_optionless_corpse_hover(uint8_t *w) {
    if (!w) return;
    if (!target_is_optionless_corpse(w)) {
        if (s_corpse_hover_suppressed) {
            s_corpse_hover_suppressed = false;
            /* If a previously suppressed corpse gained context options while
             * still targeted, clear the target once so the scanner rebuilds
             * its name label on the next frame. */
            if (wread16(w, 0x01F6u) == 0x0099u &&
                wread16(w, 0x01FAu) < 0x58u) {
                wwrite16(w, 0x01F6u, 0xFFFFu);
                wwrite16(w, 0x01FAu, 0xFFFFu);
            }
        }
        return;
    }
    /* Normally the scanner's label open is already skipped by our $80F92D
     * wrapper; close any label that was already active before this hover. */
    close_target_label_windows_game(w);
    s_corpse_hover_suppressed = true;
}

/* True when the pending $80F92D call is the glove scanner building its green
 * bottom-right target-name box (row 23, right-aligned to column 30, 3 rows). */
static bool target_label_open_args(const uint8_t *w) {
    if (!w) return false;
    uint16_t tx = wread16(w, 0x0000u);
    uint16_t cols = wread16(w, 0x0004u);
    if (wread16(w, 0x0002u) != 23u) return false;
    if (wread16(w, 0x0006u) != 3u) return false;
    if ((wread16(w, 0x0008u) & 0x0800u) == 0) return false;
    return cols >= 3u && cols <= 29u && tx >= 1u && tx + cols == 30u;
}

/* Pick an unused window handle so the scanner's later $80BE2B close can call
 * $80FA08 safely even though we skipped actually opening the label. */
static uint16_t dummy_window_handle_offset(const uint8_t *w) {
    for (int i = 15; i >= 0; i--) {
        if (wread16(w, 0x0242u + (uint32_t)(i * 2)) != 0xFFFFu)
            return (uint16_t)(i * 2);
    }
    return 0x001Eu;
}

/* Skip creating target-name labels for optionless corpses inside the scanner.
 * Letting the label open and then closing it after $80BC8E returns still shows
 * it for a frame because opening uploads the box tilemap immediately. */
static void sr_f92d_wrapper(void) {
    uint8_t *w = bus_get_wram();
    if (w && s_in_target_scan && !s_skip_target_label_text &&
        target_label_open_args(w) && target_is_optionless_corpse(w)) {
        wwrite16(w, 0x0000u, dummy_window_handle_offset(w));
        s_skip_target_label_text = true;
        return;
    }
    gen_80F92D();
}

static void sr_fe33_wrapper(void) {
    if (s_skip_target_label_text) {
        s_skip_target_label_text = false;
        return;
    }
    gen_80FE33();
}

static bool cursor_target_choice_active(const uint8_t *w) {
    if (!w) return false;
    if (sr_game_menu_loop_active()) return false;
    if (wread16(w, 0x01F4) != 0xFFFFu ||
        wread16(w, 0x1DC3) != 0xFFFFu)
        return false;
    /* The scripted "Use on:" / "Give to:" prompt is identifiable by its
     * rendered window.  Other notices (Examine/Pick Up) retain the same
     * cursor/target words and must not activate item targeting. */
    return item_target_prompt_active(w);
}

static bool cursor_target_mode_active(const uint8_t *w) {
    /* The scripted target choice keeps the hand cursor and $1DC3 set while
     * the field input script is suspended.  Do not require $01D8 here: the
     * glove kind is only latched after the first movement in this state.
     * Also require the held item actor at the member position: arbitrary
     * notices (Examine, Pick Up, etc.) retain the same cursor/target words. */
    return cursor_target_choice_active(w) &&
           target_item_kind(w) != 0xFFFFu;
}

/* True when the field cursor/input layer should stay live.  The field input
 * script ($80DFDE) pauses during scripted actions such as weapon firing; keep
 * the aiming cursor alive through that pause.  In hand mode, however, a paused
 * field script normally means a menu/dialogue/context menu is up, so the cursor
 * must not keep the layer in field mode.  Pressing Start explicitly marks the
 * status menu even while aiming.  Scripted item targeting is the exception:
 * the game has deliberately entered "Use on:" or "Give to:" mode and needs
 * the cursor. */
static bool field_layer_active(uint16_t cur_mode, const uint8_t *w) {
    if (sr_game_menu_loop_active()) return false;
    /* Companion "Target" ($808D0B) and "Move to" ($80C6F4) commands run a
     * blocking hand-cursor selection loop inside the script VM while the
     * normal field input script is paused.  Keep the mouse cursor live for
     * those deliberate target/destination choices. */
    if (s_script_targeting) return true;
    if (cursor_target_mode_active(w)) return true;
    if (!s_have_gameplay_frame) {
        /* A save state can be loaded directly into weapon or magic aiming
         * mode before the first field input frame is recorded.  Keep that
         * aiming cursor alive so loading the save does not turn a held mouse
         * fire button into a hand-context action. */
        return cur_mode == 0xFFFE || cur_mode == 0xFFFD;
    }
    if ((s_frame - s_last_gameplay_frame) <= 4) return true;
    if (cur_mode != 0xFFFE && cur_mode != 0xFFFD) return false;
    if (s_start_menu_seen) return false;
    /* The field script's "Cast spell" action-menu path runs its own
     * target-choice state: it sets cursor mode $FFFD without the X-button
     * magic flag $1D7B (and the field input script itself pauses inside the
     * targeting command).  Keep treating that as live gameplay for as long as
     * the script leaves the magic cursor up. */
    if (cur_mode == 0xFFFD && w && wread16(w, 0x1D7B) == 0) return true;
    return (s_frame - s_last_gameplay_frame) <= 120;
}

static bool mouse_gameplay_active(void) {
    if (!platform_mouse_input_enabled() || platform_is_headless()) return false;
    uint8_t *w = bus_get_wram();
    if (s_script_targeting) return true;
    if (cursor_target_mode_active(w)) return true;
    uint16_t mode = w ? wread16(w, 0x01F4) : 0;
    if (!cursor_mode_active(mode)) mode = 0;
    return field_layer_active(mode, w);
}

static void wwrite16(uint8_t *w, uint32_t a, uint16_t v) {
    w[a] = (uint8_t)(v & 0xFF);
    w[a + 1] = (uint8_t)(v >> 8);
}

static bool begin_weapon_mode(uint8_t *w) {
    /* The game's own A-button path only enters weapon mode when a weapon is
     * equipped ($7E3C31 is non-negative). */
    if (wread16(w, 0x3C31) & 0x8000u) return false;

    /* Mirror $80E043's full setup: $80BC50 cursor mode/origin/tile, plus the
     * weapon animation state it derives from $7E3C34 and initializes through
     * $80A912.  Skipping that animation setup corrupts Jake's frame data as
     * soon as the weapon fires. */
    wwrite16(w, 0x01F4, 0xFFFE);
    wwrite16(w, 0x0200, 0x05E4);
    wwrite16(w, 0x0202, 0x0BE8);
    wwrite16(w, 0x0204, 0xFFFE);
    wwrite16(w, 0x01D79, 0xFFFF);
    wwrite16(w, 0x01D7B, 0x0000);

    uint16_t v = (uint16_t)(wread16(w, 0x3C34) & 0x00FFu);
    uint16_t anim = (v < 7) ? 4 : 7;
    wwrite16(w, 0x0002, anim);
    wwrite16(w, 0x01D85, (uint16_t)(anim + 1));
    /* Mark the actor idle so resuming movement after aiming runs $80DE91's
     * idle->run animation transition instead of sliding in the aim frame. */
    wwrite16(w, 0x01D77, 0xFFFF);
    s_weapon_anim_pending = true;
    s_idle_anim_pending = false;
    s_weapon_anim_value = anim;
    s_was_moving = false;
    return true;
}

/* Enter magic targeting mode, mirroring the game's X-button setup at
 * $80E0A3 -> $80E0DB: $80BC69 cursor mode/origin/tile, the $1D7B magic aim
 * flag, and animation state 3 through $80A912.  The game only enters this
 * mode when the magic script flag $3C13 is non-zero. */
static bool begin_magic_mode(uint8_t *w) {
    if (wread16(w, 0x3C13) == 0) return false;
    wwrite16(w, 0x01F4, 0xFFFD);
    wwrite16(w, 0x0200, 0x0600);
    wwrite16(w, 0x0202, 0x0C00);
    wwrite16(w, 0x0204, 0xFFFD);
    wwrite16(w, 0x01D79, 0x0000);
    wwrite16(w, 0x01D7B, 0xFFFF);
    s_magic_anim_pending = true;
    s_weapon_anim_pending = false;
    s_idle_anim_pending = false;
    s_was_moving = false;
    s_cast_queue = 0;
    s_cast_gap = 0;
    return true;
}

static void begin_hand_mode(uint8_t *w, bool reset_animation) {
    wwrite16(w, 0x01F4, 0xFFFF);
    wwrite16(w, 0x0200, 0x0600);
    wwrite16(w, 0x0202, 0x0C00);
    wwrite16(w, 0x0204, 0xFFFF);
    wwrite16(w, 0x01D79, 0x0000);
    wwrite16(w, 0x01D7B, 0x0000);
    /* The game's B / L / R cancel path clears $01F4 and calls $80A912 with
     * idle animation 0.  Re-entering hand mode from that reset must mark the
     * idle->run transition pending, or $80DE91 will keep moving Jake while
     * leaving the idle frame displayed (sliding until he fully stops). */
    wwrite16(w, 0x01D77, 0xFFFF);
    if (reset_animation) {
        wwrite16(w, 0x0002, 0x0000);
        s_idle_anim_pending = true;
        s_weapon_anim_pending = false;
    }
}

static void set_game_dpad(uint16_t bits) {
    uint8_t *w = bus_get_wram();
    if (!w) return;
    uint16_t pad = wread16(w, 0x01E6);
    pad = (uint16_t)((pad & 0xF0FFu) | (bits & 0x0F00u));
    wwrite16(w, 0x01E6, pad);
}

static bool mask_has_movement(uint16_t mask) {
    bool up    = (mask & (1u << SNES_BTN_IDX_UP)) != 0;
    bool down  = (mask & (1u << SNES_BTN_IDX_DOWN)) != 0;
    bool left  = (mask & (1u << SNES_BTN_IDX_LEFT)) != 0;
    bool right = (mask & (1u << SNES_BTN_IDX_RIGHT)) != 0;
    return (right != left) || (down != up);
}

/* Upload the active cursor graphic directly into its reserved VRAM tiles.
 * $80C03B normally does this through DMA, which also changes VMADD/VMAIN and
 * DMA channel 0.  Issuing that every frame can corrupt a scripted map loader
 * that is writing VRAM across frame boundaries, so refresh the reserved
 * cursor words directly and leave all PPU transfer state untouched. */

static const SrItemIcon *item_icon_for_kind(uint16_t kind) {
    for (size_t i = 0; i < sizeof(sr_item_icons) / sizeof(sr_item_icons[0]); i++) {
        if (sr_item_icons[i].kind == kind) return &sr_item_icons[i];
    }
    return NULL;
}

static bool object_kind_present(const uint8_t *w, uint16_t kind) {
    for (int slot = 0; slot <= 0x56; slot += 2) {
        if (wread16(w, 0x3F04 + slot) == kind) return true;
    }
    return false;
}

/* The item-use/give script creates the held item as a live actor object at the
 * player's position before the target prompt appears.  Object kind words are
 * at $7E:3F04, indexed by the even object slot; the player's object slot is
 * at $7E:0CDE.  Pick the nearest icon-capable object to the player so a scene
 * actor in an earlier object slot (e.g. an Orc) is not mistaken for the item. */
static uint16_t target_item_kind(const uint8_t *w) {
    if (!w) return 0xFFFFu;
    uint16_t player_slot = wread16(w, 0x0CDE);
    bool player_valid = player_slot <= 0x56u && !(player_slot & 1u);
    int px = player_valid ? (int)wread16(w, 0x0E44 + player_slot) : 0;
    int py = player_valid ? (int)wread16(w, 0x0E9C + player_slot) : 0;
    int ph = player_valid ? (int)wread16(w, 0x0EF4 + player_slot) : 0;
    uint16_t best_kind = 0xFFFFu;
    int best_distance = 0x7FFFFFFF;
    for (int slot = 0; slot <= 0x56; slot += 2) {
        if (player_valid && slot == player_slot) continue;
        uint16_t kind = wread16(w, 0x3F04 + slot);
        if (!item_icon_for_kind(kind)) continue;
        if (!player_valid) return kind;
        int x = (int)wread16(w, 0x0E44 + slot);
        int y = (int)wread16(w, 0x0E9C + slot);
        int h = (int)wread16(w, 0x0EF4 + slot);
        int dx = x >= px ? x - px : px - x;
        int dy = y >= py ? y - py : py - y;
        int dh = h >= ph ? h - ph : ph - h;
        int distance = dx + dy + dh;
        if (distance < best_distance) {
            best_distance = distance;
            best_kind = kind;
        }
    }
    return best_kind;
}

static uint16_t abs_diff16(uint16_t a, uint16_t b) {
    uint16_t d = (uint16_t)(a - b);
    return (d & 0x8000u) ? (uint16_t)(0u - d) : d;
}

/* True when the object under the glove is a nearby ground Nuyen pile.
 * Actor kind $009E is the game's money bag (its target label is "Nuyen").
 * Use the same range test as the game's direct action routine at $80:BF0B:
 * |dx| + |dy| < $00A1 and |dz| < $0081 (object coordinates are 4x pixels).
 * Scripted Use/Give targeting and cancel/restore states are excluded so a
 * held-item prompt still treats the Nuyen as a target rather than looting it. */
static bool nuyen_direct_pickup_ready(const uint8_t *w) {
    if (!w || s_script_targeting || s_target_cancel_hold > 0 ||
        s_target_restore_hold > 0 || cursor_target_mode_active(w))
        return false;
    if (wread16(w, 0x01F6) != 0x009Eu) return false;
    uint16_t target = wread16(w, 0x01FA);
    if (target > 0x56u || (target & 1u)) return false;
    if (wread16(w, 0x3F04u + target) != 0x009Eu) return false;
    uint16_t player = wread16(w, 0x0CDEu);
    if (player > 0x56u || (player & 1u)) return false;
    if (wread16(w, 0x3F04u + player) == 0xFFFFu) return false;
    uint16_t dx = abs_diff16(wread16(w, 0x0E44u + player),
                             wread16(w, 0x0E44u + target));
    uint16_t dy = abs_diff16(wread16(w, 0x0E9Cu + player),
                             wread16(w, 0x0E9Cu + target));
    uint16_t dz = abs_diff16(wread16(w, 0x0EF4u + player),
                             wread16(w, 0x0EF4u + target));
    return ((uint32_t)dx + (uint32_t)dy) < 0x00A1u && dz < 0x0081u;
}

static void upload_cursor_source(uint8_t bank, uint16_t address,
                                 uint16_t vram_word) {
    for (int i = 0; i < 64; i += 2) {
        uint16_t lo = bus_read8(bank, (uint16_t)(address + i));
        uint16_t hi = bus_read8(bank, (uint16_t)(address + i + 1));
        snesrecomp_write_vram((uint16_t)(vram_word + (i >> 1)),
                              (uint16_t)(lo | (hi << 8)));
    }
}

static void refresh_cursor_tile(uint8_t *w) {
    uint16_t mode = wread16(w, 0x01F4);
    if (!cursor_mode_active(mode)) return;

    /* During item targeting (Use on: / Give to:), use the selected item's
     * first action picture as the cursor.  The two picture halves use the same
     * VRAM layout as the normal hand/weapon cursor. */
    if (cursor_target_mode_active(w)) {
        const SrItemIcon *item = item_icon_for_kind(target_item_kind(w));
        if (item) {
            upload_cursor_source((uint8_t)item->src0_bank, item->src0_addr, 0);
            upload_cursor_source((uint8_t)item->src1_bank, item->src1_addr, 0x100);
            return;
        }
    }

    uint16_t src;
    if (mode == 0xFFFE) src = 0xFB8A;      /* weapon */
    else if (mode == 0xFFFD) src = 0xFC8A; /* magic */
    else src = 0xFC0A;                     /* hand */

    upload_cursor_source(0x8D, src, 0);
    upload_cursor_source(0x8D, (uint16_t)(src + 64), 0x100);
}

static void update_cursor_from_mouse(uint8_t *w) {
    int mx, my;
    if (!platform_mouse_to_snes(&mx, &my)) return;
    bool wide = snesrecomp_wide_view_enabled();
    /* Lift the sprite hotspot slightly so the visible cursor sits under the
     * pointer, matching the in-game cursor sprite's pixel layout. */
    int logical_x = mx - 5;
    int y = my - 4;
    if (logical_x < 0) logical_x = 0;
    if (logical_x > (wide ? 351 : 255)) logical_x = wide ? 351 : 255;
    if (y < 3) y = 3;
    if (y > 223) y = 223;
    s_wide_cursor_x = logical_x;
    s_wide_cursor_y = y;

    /* The game's own cursor storage is an 8.8 fixed-point 0..255 coordinate.
     * Keep that native coordinate clamped for game logic/targeting; the OAM
     * cursor is overridden below with the full wide logical coordinate. */
    int native_x = wide ? (logical_x - 48) : logical_x;
    if (native_x < 0) native_x = 0;
    if (native_x > 255) native_x = 255;
    wwrite16(w, 0x01F0, (uint16_t)(native_x << 8));
    wwrite16(w, 0x01F2, (uint16_t)(y << 8));
}

/* Wide View target scan helpers used by the patched generated scanner
 * ($80BC8E).  The original scanner reads the cursor from the game's 8-bit
 * native cursor X, so actors in the 48px side margins could never be targeted.
 * In live mouse play with Wide View, feed it the signed native coordinate
 * (-48..303) and use signed hitbox range checks instead. */
bool sr_wide_target_scan_active(void) {
    return snesrecomp_wide_view_enabled() && !platform_is_headless() &&
           platform_mouse_input_enabled();
}

int sr_wide_target_cursor_x(void) {
    return s_wide_cursor_x - 48;
}

/* Encode a logical cursor X into the PPU's 9-bit wide-sprite mapping. */
static uint16_t encode_cursor_oam_x(int logical_x) {
    if (logical_x < 0) logical_x = 0;
    if (logical_x > 351) logical_x = 351;
    if (logical_x < 48) return (uint16_t)(256 + logical_x);
    if (logical_x < 304) return (uint16_t)(logical_x - 48);
    return (uint16_t)logical_x;
}

/* Target highlight: clone OBJ palette 0 into an unused OBJ palette with a red
 * tint, then point the cursor OAM entry at that palette while a valid target is
 * under the crosshair.  Palette 0 is shared by actors, so it must stay intact. */
#define SR_CGRAM_OBJ_BASE 0x80u
static int s_red_palette = -1;

static void cgram_write(uint16_t addr, uint16_t color) {
    bus_write8(0, 0x2121, (uint8_t)addr);
    bus_write8(0, 0x2122, (uint8_t)(color & 0xFF));
    bus_write8(0, 0x2122, (uint8_t)(color >> 8));
}

static uint16_t cgram_read(uint16_t addr) {
    bus_write8(0, 0x2121, (uint8_t)addr);
    uint8_t lo = bus_read8(0, 0x213B);
    uint8_t hi = bus_read8(0, 0x213B);
    return (uint16_t)(lo | ((uint16_t)(hi & 0x7F) << 8));
}

static uint16_t red_tint(uint16_t color) {
    int r = color & 0x1F;
    int g = (color >> 5) & 0x1F;
    int b = (color >> 10) & 0x1F;
    int lum = (r * 2 + g * 4 + b) / 7;
    if ((r | g | b) && lum < 2) lum = 2;
    return (uint16_t)lum; /* pure red ramp, R in bits 0-4 */
}

/* Count visible OAM sprites that use an OBJ palette.  Unused OBJ palette slots
 * can retain stale CGRAM colors from earlier frames/rooms, so CGRAM zero-checks
 * wrongly report every slot as occupied later in a session.  OAM attributes
 * tell us which palettes are actually in use now; sprite 0 is the glove cursor
 * and unused entries are parked at Y >= 0xF0. */
static int oam_palette_use_count(const uint8_t *w, int pal) {
    if (!w) return 0;
    int count = 0;
    for (int i = 0; i < 128; i++) {
        uint32_t base = 0x3CE4u + (uint32_t)(i * 4);
        uint8_t y = w[base + 1];
        if (y >= 0xF0) continue;
        uint8_t attr = w[base + 3];
        if (((attr >> 1) & 7u) == (uint8_t)pal) count++;
    }
    return count;
}

static bool sprite_palette_free(int pal) {
    uint16_t base = (uint16_t)(SR_CGRAM_OBJ_BASE + pal * 16);
    for (int i = 1; i < 16; i++) {
        if (cgram_read((uint16_t)(base + i)) != 0) return false;
    }
    return true;
}

static int find_free_sprite_palette(const uint8_t *w) {
    /* Prefer the highest palette not referenced by any visible sprite.  The
     * CGRAM contents of such a slot may be stale, but apply_red_palette writes
     * over them and the game re-uploads the palette if it later assigns that
     * slot to an object.  If every OBJ palette is in use, hijack the least
     * used slot rather than leaving the crosshair permanently white. */
    int best = 7, best_count = 0x7fffffff;
    for (int pal = 7; pal >= 1; pal--) {
        int n = oam_palette_use_count(w, pal);
        if (n == 0) return pal;
        if (n < best_count) {
            best_count = n;
            best = pal;
        }
    }
    if (best_count == 0x7fffffff) {
        for (int pal = 7; pal >= 1; pal--) {
            if (sprite_palette_free(pal)) return pal;
        }
    }
    return best;
}

static void apply_red_palette(int pal) {
    uint16_t dst = (uint16_t)(SR_CGRAM_OBJ_BASE + pal * 16);
    for (int i = 1; i < 16; i++) {
        uint16_t src_color = cgram_read((uint16_t)(SR_CGRAM_OBJ_BASE + i));
        cgram_write((uint16_t)(dst + i), red_tint(src_color));
    }
}

static void clear_red_palette(const uint8_t *w) {
    if (s_red_palette <= 0) return;
    /* Do not wipe a palette that a visible sprite now uses: the game may have
     * uploaded its real colors this frame. */
    if (!w || oam_palette_use_count(w, s_red_palette) == 0) {
        uint16_t base = (uint16_t)(SR_CGRAM_OBJ_BASE + s_red_palette * 16);
        for (int i = 1; i < 16; i++) cgram_write((uint16_t)(base + i), 0);
    }
    s_red_palette = -1;
}

static void set_player_velocity(uint8_t *w, int dx, int dy) {
    uint16_t idx = wread16(w, 0x0CDE);
    if (idx >= 0x1000) return; /* no player / invalid actor index */

    int vx = 0, vy = 0;
    if (dx > 0 && dy == 0)      { vx = -3; vy =  3; }
    else if (dx < 0 && dy == 0) { vx =  3; vy = -3; }
    else if (dx == 0 && dy > 0) { vx = -3; vy = -3; }
    else if (dx == 0 && dy < 0) { vx =  3; vy =  3; }
    else if (dx > 0 && dy > 0)  { vx = -4; vy =  0; }
    else if (dx < 0 && dy > 0)  { vx =  0; vy = -4; }
    else if (dx > 0 && dy < 0)  { vx =  0; vy =  4; }
    else if (dx < 0 && dy < 0)  { vx =  4; vy =  0; }

    uint32_t xa = 0x0D3C + idx;
    uint32_t ya = 0x0D94 + idx;
    if (xa + 1 >= 0x2000 || ya + 1 >= 0x2000) return;
    wwrite16(w, xa, (uint16_t)(int16_t)vx);
    wwrite16(w, ya, (uint16_t)(int16_t)vy);
}

/* The game's modal menus ($80A654/$80A632) draw their choices into a normal
 * window record: $7E:2000+handle is the tilemap base, $7E:2020+handle the
 * column count, $7E:2040+handle the row count, and $1DB3/$1DB1/$1DB7 track the
 * selected entry, scroll base and first row.  Return the visible menu row
 * under the host pointer (0-based), or -1 outside the menu.  When a row is
 * found, *entry_offset is the $1DB3 value that selects it and *menu_key
 * identifies the current window so hover state resets when the menu changes. */
static int menu_pointer_row(const uint8_t *w, uint16_t *entry_offset,
                            uint32_t *menu_key) {
    if (!w || !sr_game_menu_loop_active()) return -1;
    uint16_t handle = wread16(w, 0x0000);
    if ((handle & 1u) || handle >= 0x20u) return -1;
    if (wread16(w, 0x0242u + handle) != 0xFFFFu) return -1;
    uint16_t tm = wread16(w, 0x2000u + handle);
    uint16_t cols = wread16(w, 0x2020u + handle);
    uint16_t rows = wread16(w, 0x2040u + handle);
    if (cols < 3 || rows < 3) return -1;
    uint32_t tile = (uint32_t)(tm >> 1);
    int tx = (int)(tile & 31u);
    int ty = (int)(tile >> 5);
    if (tx + (int)cols > 32 || ty + (int)rows > 32) return -1;

    int px, py;
    if (!platform_mouse_to_snes(&px, &py)) return -1;
    if (snesrecomp_wide_view_enabled()) px -= 48;

    int x0 = tx * 8;
    int y0 = ty * 8;
    int wpx = (int)cols * 8;
    int hpx = (int)rows * 8;
    if (px < x0 || px >= x0 + wpx || py < y0 || py >= y0 + hpx) return -1;
    /* One-tile border on all sides; rows are one 8-pixel tile high. */
    if (py < y0 + 8 || py >= y0 + hpx - 8) return -1;
    int row = (py - (y0 + 8)) / 8;
    int visible = (int)rows - 2;
    if (row < 0 || row >= visible) return -1;

    uint16_t scroll = wread16(w, 0x1DB1u);
    uint16_t row_base = wread16(w, 0x1DB7u);
    if (row < (int)row_base) return -1;
    uint32_t off = (uint32_t)scroll + 2u * (uint32_t)(row - (int)row_base);
    if (off > 0x7FFEu) return -1;
    /* Ignore blank trailing rows: the entry pointer array is zero there. */
    uint16_t entries = wread16(w, 0x0008u);
    uint16_t entries_bank = wread16(w, 0x000Au);
    if (entries_bank == 0x7Eu && (uint32_t)entries + off + 1u < 0x20000u &&
        wread16(w, (uint32_t)entries + off) == 0)
        return -1;

    if (entry_offset) *entry_offset = (uint16_t)off;
    if (menu_key) {
        *menu_key = ((uint32_t)handle << 24) ^ ((uint32_t)tm << 8) ^
                    ((uint32_t)cols << 4) ^ (uint32_t)rows;
    }
    return row;
}

/* Translate host wheel/left/right gestures into SNES menu navigation when a
 * game menu (not the field cursor) is active.  Shadowrun's script menus treat
 * B/A/X/Y/Start as confirm/select and Select as back/cancel; the wheel drives
 * D-pad up/down. Pulses are held for two frames with a release gap so the
 * game's edge-triggered menu code reliably sees each step. */
static void menu_mouse_override(uint16_t *mask, bool menu, bool left_new,
                                bool right_new, int wheel) {
    if (!menu) {
        s_menu_wheel_queue = 0;
        s_menu_wheel_hold = 0;
        s_menu_wheel_gap = 0;
        s_menu_select_hold = 0;
        s_menu_select_gap = 0;
        s_menu_back_hold = 0;
        s_menu_back_gap = 0;
        return;
    }
    s_menu_wheel_queue += wheel;
    if (s_menu_wheel_queue > 16) s_menu_wheel_queue = 16;
    if (s_menu_wheel_queue < -16) s_menu_wheel_queue = -16;

    uint16_t add = 0;
    if (s_menu_wheel_hold > 0) {
        add |= s_menu_wheel_btn;
        s_menu_wheel_hold--;
        if (s_menu_wheel_hold == 0) s_menu_wheel_gap = 1;
    } else if (s_menu_wheel_gap > 0) {
        s_menu_wheel_gap--;
    } else if (s_menu_wheel_queue != 0) {
        int dir = s_menu_wheel_queue > 0 ? 1 : -1;
        s_menu_wheel_queue -= dir;
        s_menu_wheel_btn = (uint16_t)(1u << (dir > 0 ? SNES_BTN_IDX_UP
                                                     : SNES_BTN_IDX_DOWN));
        s_menu_wheel_hold = 1;
        add |= s_menu_wheel_btn;
    }

    if (left_new && s_menu_select_hold == 0 && s_menu_select_gap == 0)
        s_menu_select_hold = 2;
    if (s_menu_select_hold > 0) {
        add |= (uint16_t)(1u << SNES_BTN_IDX_B);
        s_menu_select_hold--;
        if (s_menu_select_hold == 0) s_menu_select_gap = 1;
    } else if (s_menu_select_gap > 0) {
        s_menu_select_gap--;
    }

    if (right_new && s_menu_back_hold == 0 && s_menu_back_gap == 0)
        s_menu_back_hold = 2;
    if (s_menu_back_hold > 0) {
        add |= (uint16_t)(1u << SNES_BTN_IDX_SELECT);
        s_menu_back_hold--;
        if (s_menu_back_hold == 0) s_menu_back_gap = 1;
    } else if (s_menu_back_gap > 0) {
        s_menu_back_gap--;
    }
    *mask |= add;
}

/* Hard-coded Enter/click screen-skip fallback: the binding system always owns
 * configured keys.  A fallback scancode is used only while it is not bound to
 * any Player 1 SNES button; if the user rebinds it, that action (including a
 * rebind of Start itself) takes over normally.  The configured Start bit in
 * the joystick mask still triggers skipping regardless of its key/pad source. */
static bool skip_fallback_key_free(SDL_Scancode sc) {
    for (int btn = 0; btn < 12; btn++)
        if (menu_overlay_key_for_button(1, btn) == (int)sc)
            return false;
    return true;
}

static bool skip_fallback_enter_down(const Uint8 *keys) {
    return (keys[SDL_SCANCODE_RETURN] && skip_fallback_key_free(SDL_SCANCODE_RETURN)) ||
           (keys[SDL_SCANCODE_KP_ENTER] && skip_fallback_key_free(SDL_SCANCODE_KP_ENTER));
}

/* Called by the Shadowrun pad filter in recomp_input_update().  Mask bits are
 * in SNES_BTN_IDX order (bit 0=B ... bit 11=R). */
void sr_input_override(uint16_t *mask) {
    s_frame++;
    if (platform_is_headless()) {
        return;
    }

    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    bool enter_down = keys[SDL_SCANCODE_RETURN] || keys[SDL_SCANCODE_KP_ENTER];
    bool skip_enter_down = skip_fallback_enter_down(keys);
    uint32_t mouse_buttons = SDL_GetMouseState(NULL, NULL);
    bool left_down  = (mouse_buttons & SDL_BUTTON_LMASK) != 0;
    bool left_new   = platform_mouse_left_take() > 0;
    bool right_new  = platform_mouse_right_take() > 0;
    int middle_new  = platform_mouse_middle_take();
    int wheel       = platform_mouse_wheel_take();

    /* Startup intro/company screens/opening cinematic: the configured Start
     * button (keyboard or gamepad, after any rebinding) skips immediately.
     * Enter (on a fresh press while not rebound to another action) and any
     * mouse click are additional fallbacks that send Start to advance/skip.
     * This is active only between a fresh reset and the title front-end or
     * first field frame; the native glue clears the flag as soon as either
     * appears. */
    extern bool sr_startup_intro_skip_active(void);
    extern void sr_startup_request_skip(void);
    if (sr_startup_intro_skip_active()) {
        const uint16_t start_mask = (uint16_t)(1u << SNES_BTN_IDX_START);
        bool bound_start = (*mask & start_mask) != 0;
        bool enter_edge = skip_enter_down && !s_skip_prev_enter;
        bool click_skip = left_new || right_new;
        if (bound_start || enter_edge || click_skip)
            sr_startup_request_skip();
        if (bound_start) {
            /* Mask already carries Start from the user's binding. */
            s_intro_skip_hold = 0;
        } else if (enter_edge || click_skip) {
            s_intro_skip_hold = 2;
        }
        s_skip_prev_enter = skip_enter_down;
        s_intro_prev_enter = enter_down; /* keep raw state for title fallback */
        if (s_intro_skip_hold > 0) {
            *mask |= start_mask;
            s_intro_skip_hold--;
        }
        menu_mouse_override(mask, false, false, false, 0);
        SDL_ShowCursor(SDL_ENABLE);
        return;
    }
    /* In-game title/main menu fallback: Arrow keys always drive the cursor and
     * Enter (or keypad Enter) confirms as Start, regardless of the configured
     * keyboard/gamepad bindings.  This is ORed on top of the normal bindings
     * and only takes effect while the game's title front-end is active.  Enter
     * uses a fresh press so holding it through the intro skip cannot select
     * START NEW GAME as soon as the title appears. */
    extern bool sr_title_menu_fallback_active(void);
    if (sr_title_menu_fallback_active()) {
        if (keys[SDL_SCANCODE_UP])    *mask |= (uint16_t)(1u << SNES_BTN_IDX_UP);
        if (keys[SDL_SCANCODE_DOWN])  *mask |= (uint16_t)(1u << SNES_BTN_IDX_DOWN);
        if (keys[SDL_SCANCODE_LEFT])  *mask |= (uint16_t)(1u << SNES_BTN_IDX_LEFT);
        if (keys[SDL_SCANCODE_RIGHT]) *mask |= (uint16_t)(1u << SNES_BTN_IDX_RIGHT);
        if (enter_down && !s_intro_prev_enter)
            *mask |= (uint16_t)(1u << SNES_BTN_IDX_START);
    }
    s_intro_prev_enter = enter_down;
    s_skip_prev_enter = skip_enter_down;
    s_intro_skip_hold = 0;

    /* Field gameplay is identified by $80DFDE being invoked by the script
     * engine.  The command can be suspended for scripted actions (firing), so
     * an active field cursor also keeps the mouse layer live.  In menus the
     * field script is suspended and the cursor is hidden, so !gameplay means a
     * game menu/dialogue is up. */
    uint8_t *wram = bus_get_wram();
    uint16_t cur_mode = wram ? wread16(wram, 0x01F4) : 0;
    if (!cursor_mode_active(cur_mode)) cur_mode = 0;
    bool field_input_live = s_have_gameplay_frame &&
                            (s_frame - s_last_gameplay_frame) <= 4;
    bool start_held = (*mask & (uint16_t)(1u << SNES_BTN_IDX_START)) != 0;
    if (field_input_live) {
        if (start_held) s_start_menu_seen = true;
        else s_start_menu_seen = false;
    }
    /* A live game menu/context-menu loop overrides field/target heuristics:
     * modal menus can leave stale cursor/target values (e.g. $1DC3=$FFFF)
     * behind, and they may run while the field script is still live. */
    bool game_menu_loop = sr_game_menu_loop_active();
    bool menu_entry = game_menu_loop && !s_prev_game_menu_loop;
    /* The scripted selection commands live across frame boundaries, where the
     * native runtime unwinds their C call stack via longjmp.  Clear the flag
     * from observable game state instead of wrapper cleanup: once the hand
     * cursor has been put away after a couple of frames, or the normal field
     * input script runs again, the selection loop is over. */
    if (s_script_targeting && cur_mode == 0 &&
        s_have_gameplay_frame && s_frame > s_script_target_frame + 1u &&
        !game_menu_loop) {
        s_script_targeting = false;
    }
    bool gameplay = !game_menu_loop &&
                    (field_input_live || s_script_targeting ||
                     (wram && cur_mode != 0 &&
                      field_layer_active(cur_mode, wram)));
    /* Hide a stale field cursor when first entering a modal menu.  Do not keep
     * clearing on every frame of the menu's post-exit grace window: the game
     * script can set a fresh cursor mode (e.g. the Cast-spell target mode uses
     * $FFFD) on the same frame the menu returns, and clearing that would make
     * the targeting cursor never appear. */
    if (!gameplay && wram && cur_mode != 0 &&
        (!game_menu_loop || menu_entry)) {
        wwrite16(wram, 0x01F4, 0x0000);
        wwrite16(wram, 0x01D79, 0x0000);
        wwrite16(wram, 0x01D7B, 0x0000);
        cur_mode = 0;
    }
    s_prev_game_menu_loop = game_menu_loop;
    if (!platform_mouse_input_enabled()) {
        if (s_was_enabled) {
            if (wram) {
                uint16_t mode = wread16(wram, 0x01F4);
                if (mode == 0xFFFF || mode == 0xFFFE) {
                    wwrite16(wram, 0x01F4, 0x0000);
                    wwrite16(wram, 0x01D79, 0x0000);
                    wwrite16(wram, 0x01D7B, 0x0000);
                }
            }
        }
        SDL_ShowCursor(SDL_ENABLE);
        s_was_enabled = false;
        s_weapon_mode = false;
        s_magic_mode = false;
        s_was_moving = false;
        s_weapon_anim_pending = false;
        s_magic_anim_pending = false;
        s_idle_anim_pending = false;
        s_suppress_left = false;
        s_menu_left_latched = false;
        s_direct_pickup_latched = false;
        s_direct_pickup_hold = 0;
        s_menu_hover_valid = false;
        s_prev_game_menu_loop = false;
        s_script_targeting = false;
        s_spell_cancel_hold = 0;
        s_spell_cancel_btn_hold = 0;
        s_move_bits = 0;
        s_cast_queue = 0;
        s_cast_gap = 0;
        menu_mouse_override(mask, !gameplay, left_new, right_new, wheel);
        return;
    }
    s_was_enabled = true;

    /* Hide the OS pointer while the game cursor is under mouse control.  The
     * launcher/pause menu explicitly restores it before its own input loop. */
    SDL_ShowCursor(gameplay ? SDL_DISABLE : SDL_ENABLE);
    uint8_t *w = gameplay ? wram : NULL;
    if (w) {
        if (cur_mode == 0xFFFE) { s_weapon_mode = true; s_magic_mode = false; }
        else if (cur_mode == 0xFFFD) { s_weapon_mode = false; s_magic_mode = true; }
        else if (cur_mode == 0xFFFF) { s_weapon_mode = false; s_magic_mode = false; }
    }

    bool move_held = mask_has_movement(*mask);
    if (gameplay && w) {
        if (cur_mode == 0) {
            /* The game deactivated the cursor.  During a weapon shot or spell
             * cast this is the expected post-action exit; don't force aim mode
             * back on. */
            bool was_aim = s_weapon_mode || s_magic_mode;
            s_weapon_mode = false;
            s_magic_mode = false;
            s_magic_anim_pending = false;
            if (was_aim && left_down) s_suppress_left = true;
            begin_hand_mode(w, was_aim && !move_held);
            cur_mode = 0xFFFF;
        }
        if (right_new) {
            if (cursor_target_mode_active(w)) {
                /* Cancel the scripted "Use on:" / "Give to:" choice.  The actual glove
                 * position is written after the mouse cursor update below so
                 * that update cannot put the glove back over a target. */
                s_target_item_kind = target_item_kind(w);
                s_target_restore_hold = 60;
                /* Keep the glove off-target and the target words cleared for as
                 * long as the prompt is active; the script can take several
                 * frames to consume B.  A fixed 2-frame hold let the cursor
                 * return over the NPC/object and re-acquire it before B was
                 * evaluated, confirming the held item instead of cancelling. */
                s_target_cancel_hold = 30;
            } else if (cur_mode == 0xFFFD && wread16(w, 0x1D7B) == 0) {
                /* Scripted "Cast spell" target choice ($809B56): it is a
                 * blocking loop that only exits on A/B/X/Y, treating a press
                 * with no target under the cursor as cancel.  Locally forcing
                 * the hand cursor would leave that loop spinning forever.
                 * Clear the target words, suppress target rescans, and send a
                 * confirm pulse so the loop takes its no-target cancel branch
                 * and returns to the field script. */
                s_spell_cancel_hold = 30;
                s_spell_cancel_btn_hold = 2;
                wwrite16(w, 0x01F6, 0xFFFF);
                wwrite16(w, 0x01FA, 0xFFFF);
            } else if (!s_script_targeting && (s_weapon_mode || s_magic_mode)) {
                s_weapon_mode = false;
                s_magic_mode = false;
                s_magic_anim_pending = false;
                if (left_down) s_suppress_left = true;
                /* If the D-pad is still held, let $80DE91 resume the run
                 * animation directly instead of resetting to idle first. */
                begin_hand_mode(w, !move_held);
                cur_mode = 0xFFFF;
            } else if (!s_script_targeting && begin_weapon_mode(w)) {
                s_weapon_mode = true;
                cur_mode = 0xFFFE;
            }
        }
        if (s_target_cancel_hold > 0 && !cursor_target_choice_active(w))
            s_target_cancel_hold = 0;
    } else {
        if (!gameplay) s_target_cancel_hold = 0;
    }

    if (!left_down) {
        s_suppress_left = false;
        s_menu_left_latched = false;
        s_direct_pickup_latched = false;
        s_direct_pickup_hold = 0;
    }
    if (!gameplay) {
        s_direct_pickup_latched = false;
        s_direct_pickup_hold = 0;
    }
    if (s_spell_cancel_hold > 0) {
        if (w && cur_mode == 0xFFFD && wread16(w, 0x1D7B) == 0) {
            wwrite16(w, 0x01F6, 0xFFFF);
            wwrite16(w, 0x01FA, 0xFFFF);
            if (s_spell_cancel_btn_hold > 0) {
                *mask |= (uint16_t)(1u << SNES_BTN_IDX_B);
                s_spell_cancel_btn_hold--;
            }
            s_spell_cancel_hold--;
        } else {
            s_spell_cancel_hold = 0;
            s_spell_cancel_btn_hold = 0;
        }
    }
    /* Left click is the SNES A button (Select / Confirm / Fire).  In hand
     * cursor mode the game's hand/action-glove confirm is the B button, so
     * also send B there: that is what opens/uses the object under the mouse
     * (A alone would only cancel the hand cursor).  The same hand-action
     * confirm applies to scripted "Use on:" / "Give to:" item targeting.
     * In magic targeting mode the game's cast button is X (the status screen
     * shows "Spell (X)"); A is the weapon button and switches to the weapon
     * cursor. Send an edge-triggered X tap per click with a release gap.
     *
     * Ground Nuyen (kind $009E) is an exception: when it is within the game's
     * own direct-action range, left click sends the SNES R direct Pick Up
     * button instead of B, skipping the Pick Up/Examine context menu.  Latch
     * the click until mouse release so the pickup removing the Nuyen cannot
     * fall through to A/B and cancel the hand cursor or open another menu. */
    bool magic_targeting = (s_magic_mode || cur_mode == 0xFFFD);
    bool hand_mode = !s_weapon_mode && cur_mode == 0xFFFF;
    if (gameplay && !s_suppress_left && !s_menu_left_latched) {
        if (magic_targeting) {
            if (left_new) s_cast_queue = 1;
            if (s_cast_gap > 0) {
                s_cast_gap--;
            } else if (s_cast_queue > 0) {
                s_cast_queue--;
                s_cast_gap = 1;
                *mask |= (uint16_t)(1u << SNES_BTN_IDX_X);
            }
        } else if (left_down) {
            if (hand_mode && s_direct_pickup_latched) {
                if (s_direct_pickup_hold > 0) {
                    *mask |= (uint16_t)(1u << SNES_BTN_IDX_R);
                    s_direct_pickup_hold--;
                }
            } else if (hand_mode && left_new &&
                       nuyen_direct_pickup_ready(w)) {
                s_direct_pickup_latched = true;
                s_direct_pickup_hold = 1; /* pulse R this frame and next */
                *mask |= (uint16_t)(1u << SNES_BTN_IDX_R);
            } else {
                /* Keep the SNES A button held for as long as the left mouse
                 * button is down.  Automatic weapons (kind 1: Uzi, and the
                 * Assault Rifle / Assault Cannon with Options -> Assault Auto
                 * ON) then repeat shots through the game's own aim animation
                 * and post-shot timer waits, which preserves each weapon's
                 * default fire rate.  Single-shot weapons still fire once
                 * because they only react to a new press. */
                *mask |= (uint16_t)(1u << SNES_BTN_IDX_A);
                if (hand_mode) {
                    *mask |= (uint16_t)(1u << SNES_BTN_IDX_B);
                }
            }
        }
    }
    if (!magic_targeting) {
        s_cast_queue = 0;
        s_cast_gap = 0;
    }
    /* Expire a magic-menu request if the field script did not reach the
     * status-screen dispatch it was paired with. */
    if (s_mouse_magic_menu_req &&
        s_frame > s_mouse_magic_menu_frame + 8u) {
        s_mouse_magic_menu_req = false;
        s_mouse_magic_menu_frame = 0;
    }
    /* Field gameplay wheel gestures both use the field Y ($4000) status-screen
     * path ($80EA58), which opens on the Items submenu ($80E53C):
     *   scroll up   -> Items / use-item list
     *   scroll down -> flag $80ECB4 dispatch to route to Magic ($80E658)
     * The wrapper around $80ECB4 consumes the flag only for that status menu
     * jump, so the physical Y button still opens Items normally. */
    if (gameplay && w && wheel != 0 &&
        !s_script_targeting && !cursor_target_mode_active(w)) {
        /* Wheel-down opens the Magic submenu, but a player with no Magic
         * attribute has no magic to equip: ignore the gesture entirely instead
         * of opening the status screen on an unusable submenu. */
        if (wheel < 0 && w[0x3BFCu] == 0u) {
            wheel = 0;
        } else {
            *mask |= (uint16_t)(1u << SNES_BTN_IDX_Y);
            if (wheel < 0) {
                s_mouse_magic_menu_req = true;
                s_mouse_magic_menu_frame = s_frame;
            } else {
                s_mouse_magic_menu_req = false;
                s_mouse_magic_menu_frame = 0;
            }
            s_weapon_mode = false;
            s_magic_mode = false;
            s_magic_anim_pending = false;
        }
    }
    /* Middle-click casts the currently equipped spell.  If the magic cursor
     * is not up yet, enter the game's X-button magic targeting setup first and
     * queue one X cast pulse for the following frame. */
    if (gameplay && w && middle_new > 0 &&
        !s_script_targeting && !cursor_target_mode_active(w) &&
        !s_weapon_mode) {
        if (!magic_targeting) {
            if (begin_magic_mode(w)) {
                s_magic_mode = true;
                cur_mode = 0xFFFD;
                magic_targeting = true;
                s_cast_gap = 0;
            }
        }
        if (magic_targeting) s_cast_queue = 1;
    }
    /* Modal-menu mouse support: hovering a row moves the game's own selection
     * through the same D-pad pulses the wheel uses (so the arrow redraws), and
     * a left click selects the row under the pointer directly before sending
     * the game's confirm button.  Without this, clicking a menu entry always
     * confirmed whichever row was already highlighted. */
    if (game_menu_loop && wram) {
        uint16_t clicked_off = 0;
        uint32_t menu_key = 0;
        int row = menu_pointer_row(wram, &clicked_off, &menu_key);
        if (!s_menu_hover_valid || menu_key != s_menu_hover_key) {
            s_menu_hover_valid = true;
            s_menu_hover_key = menu_key;
            s_menu_hover_row = -1;
        }
        if (row < 0) {
            s_menu_hover_row = -1;
        } else if (left_new) {
            wwrite16(wram, 0x1DB3u, clicked_off);
            s_menu_hover_row = row;
            s_menu_wheel_queue = 0;
            s_menu_wheel_hold = 0;
            s_menu_wheel_gap = 0;
        } else if (row != s_menu_hover_row) {
            uint16_t scroll = wread16(wram, 0x1DB1u);
            uint16_t row_base = wread16(wram, 0x1DB7u);
            uint16_t sel = wread16(wram, 0x1DB3u);
            int cur_row = (int)row_base;
            if (sel >= scroll && ((sel - scroll) & 1u) == 0u)
                cur_row += (int)((sel - scroll) >> 1);
            int delta = row - cur_row;
            s_menu_hover_row = row;
            if (delta != 0) {
                if (delta > 16) delta = 16;
                else if (delta < -16) delta = -16;
                s_menu_wheel_queue = -delta;
                s_menu_wheel_hold = 0;
                s_menu_wheel_gap = 0;
            }
        }
    } else {
        s_menu_hover_valid = false;
        s_menu_hover_row = -1;
    }
    if (!gameplay && left_new) s_menu_left_latched = true;
    menu_mouse_override(mask, !gameplay, left_new, right_new, wheel);
    if (!gameplay || !w) return;

    update_cursor_from_mouse(w);

    if (s_target_cancel_hold > 0) {
        if (cursor_target_choice_active(w)) {
            /* Move the glove cursor off any target, clear the target kind and
             * object slot, release any target-name box, then send the
             * target-choice B button.  The choice loop rescans with $80BC8E
             * before reading the button, so the cursor must not stay over an
             * object or B would confirm it; the wrapper also suppresses that
             * rescan while this cancellation is pending. */
            wwrite16(w, 0x01F0, 0x0300);
            wwrite16(w, 0x01F2, 0x0300);
            wwrite16(w, 0x01F6, 0xFFFF);
            wwrite16(w, 0x01FA, 0xFFFF);
            release_target_label_windows(w);
            *mask |= (uint16_t)(1u << SNES_BTN_IDX_B);
            s_target_cancel_hold--;
        } else {
            s_target_cancel_hold = 0;
        }
    } else if (s_target_restore_hold > 0) {
        if ((s_target_item_kind == 0xFFFFu ||
             !object_kind_present(w, s_target_item_kind) ||
             !item_target_prompt_active(w))) {
            /* The item-use/give script has removed the held item or closed its
             * target prompt and returned to field play.  Clear the stale
             * target-choice words and put the normal hand cursor back. */
            wwrite16(w, 0x1DC3, 0x0000);
            wwrite16(w, 0x01F6, 0xFFFF);
            wwrite16(w, 0x01FA, 0xFFFF);
            wwrite16(w, 0x01D79, 0x0000);
            wwrite16(w, 0x01D7B, 0x0000);
            release_target_label_windows(w);
            begin_hand_mode(w, false);
            s_weapon_mode = false;
            s_magic_mode = false;
            s_magic_anim_pending = false;
            cur_mode = 0xFFFF;
            s_target_restore_hold = 0;
            s_target_item_kind = 0xFFFFu;
        } else {
            s_target_restore_hold--;
        }
    }

    /* Keep the cursor graphics in sync even if the game overwrites VRAM tile
     * 0 during scene/tile loading.  This is done by the NMI wrapper's direct
     * VRAM refresh, not by re-requesting $80C03B's DMA. */

    /* D-pad moves Jake independently of the cursor in hand/interact mode.
     * While the weapon or magic cursor is active he braces to aim and stands
     * still, so suppress both the movement velocity and the D-pad bits the
     * game sees.  The game's own movement routine consumes these bits in
     * sr_df35_wrapper(); $80BE3D is bypassed below to stop cursor movement. */
    bool up    = (*mask & (1u << SNES_BTN_IDX_UP)) != 0;
    bool down  = (*mask & (1u << SNES_BTN_IDX_DOWN)) != 0;
    bool left  = (*mask & (1u << SNES_BTN_IDX_LEFT)) != 0;
    bool right = (*mask & (1u << SNES_BTN_IDX_RIGHT)) != 0;
    int dx = (right && !left) ? 1 : ((left && !right) ? -1 : 0);
    int dy = (down && !up) ? 1 : ((up && !down) ? -1 : 0);
    if (s_weapon_mode || s_magic_mode) {
        up = down = left = right = false;
        dx = dy = 0;
    }
    set_player_velocity(w, dx, dy);

    s_move_bits = 0;
    if (dx > 0)      s_move_bits |= 0x0100;
    else if (dx < 0) s_move_bits |= 0x0200;
    if (dy > 0)      s_move_bits |= 0x0400;
    else if (dy < 0) s_move_bits |= 0x0800;

    /* When the pad is released, make sure the latched game copy also drops
     * the D-pad bits; otherwise the one-frame joypad latency can make the
     * idle transition look like another movement frame. */
    if (!s_move_bits) {
        *mask &= (uint16_t)~((1u << SNES_BTN_IDX_UP) |
                             (1u << SNES_BTN_IDX_DOWN) |
                             (1u << SNES_BTN_IDX_LEFT) |
                             (1u << SNES_BTN_IDX_RIGHT));
    }
}

/* Cursor update: normally $80BE3D moves the cursor with the D-pad and clears
 * the target while the pad is held.  In mouse mode the cursor is already at
 * the host pointer, so run only the game's target scan. */
static void sr_be3d_wrapper(void) {
    /* During right-click cancellation, leave the target words cleared so the
     * choice reads the no-target cancel branch instead of re-acquiring the
     * object under the mouse pointer. */
    if (s_target_cancel_hold > 0 || s_spell_cancel_hold > 0) return;
    if (mouse_gameplay_active()) {
        uint8_t *w = bus_get_wram();
        if (w && cursor_mode_active(wread16(w, 0x01F4))) {
            /* $80BC8E detects the target under the cursor, but $80BE08 also
             * drags the cursor toward an already-tracked enemy (the original
             * lock-on behavior).  Keep the target for firing/UI, then put the
             * cursor back under the mouse so aiming has no lock-on pull. */
            uint16_t cx = wread16(w, 0x01F0);
            uint16_t cy = wread16(w, 0x01F2);
            /* The original $80BE3D skips target scanning while moving to
             * stay within the frame's CPU budget.  Keep scanning active for
             * mouse play, but pause the emulated clock for this extra scan so
             * it cannot steal frame time and cause stutter. */
            if (s_move_bits) recomp_clock_pause();
            s_in_target_scan = true;
            gen_80BC8E();
            s_in_target_scan = false;
            s_skip_target_label_text = false;
            if (s_move_bits) recomp_clock_resume();
            wwrite16(w, 0x01F0, cx);
            wwrite16(w, 0x01F2, cy);
            if (wread16(w, 0x01F4u) == 0xFFFFu &&
                !cursor_target_mode_active(w) && !s_script_targeting)
                suppress_optionless_corpse_hover(w);
            return;
        }
    }
    gen_80BE3D();
}

static void sr_bc8e_wrapper(void) {
    if (s_target_cancel_hold > 0 || s_spell_cancel_hold > 0) return;
    if (mouse_gameplay_active()) {
        uint8_t *w = bus_get_wram();
        if (w) {
            /* $80BC8E acquires a target and then, when the same target is
             * scanned again, runs its lock-on cursor drag.  Scripted item
             * targeting calls this routine directly (not only through
             * $80BE3D), so preserve the mouse cursor around every call while
             * keeping the acquired target words ($01F6/$01FA) for the game. */
            uint16_t cx = wread16(w, 0x01F0);
            uint16_t cy = wread16(w, 0x01F2);
            if (s_move_bits) recomp_clock_pause();
            s_in_target_scan = true;
            gen_80BC8E();
            s_in_target_scan = false;
            s_skip_target_label_text = false;
            if (s_move_bits) recomp_clock_resume();
            wwrite16(w, 0x01F0, cx);
            wwrite16(w, 0x01F2, cy);
            if (wread16(w, 0x01F4u) == 0xFFFFu &&
                !cursor_target_mode_active(w) && !s_script_targeting)
                suppress_optionless_corpse_hover(w);
            return;
        }
    }
    gen_80BC8E();
}

/* NMI cursor draw: reassert the mouse position just before $80C03B emits the
 * OAM cursor, so a one-frame target-lock correction can never make the visible
 * pointer jump even if the main-thread scan was interrupted at a frame edge. */
static void sr_c03b_wrapper(void) {
    int red_pal = -1;
    bool active = mouse_gameplay_active();
    uint8_t *w = bus_get_wram();
    if (active && w) {
        uint16_t mode = wread16(w, 0x01F4);
        if (cursor_mode_active(mode)) {
            update_cursor_from_mouse(w);
            refresh_cursor_tile(w);
        }
        bool crosshair = (mode == 0xFFFE || mode == 0xFFFD);
        bool target_valid = (wread16(w, 0x01F6) & 0x8000u) == 0;
        if (crosshair && target_valid) {
            if (s_red_palette <= 0 ||
                oam_palette_use_count(w, s_red_palette) > 0)
                s_red_palette = find_free_sprite_palette(w);
            if (s_red_palette > 0) {
                apply_red_palette(s_red_palette);
                red_pal = s_red_palette;
            }
        } else {
            clear_red_palette(w);
        }
    } else {
        clear_red_palette(w);
    }
    gen_80C03B();
    if (active && snesrecomp_wide_view_enabled()) {
        if (w && cursor_mode_active(wread16(w, 0x01F4))) {
            uint16_t raw = encode_cursor_oam_x(s_wide_cursor_x);
            snesrecomp_set_sprite0_oam_x((uint8_t)(raw & 0xFFu),
                                         (raw & 0x100u) != 0);
        }
    }
    if (red_pal > 0) {
        /* Rewrite just the cursor's OAM attribute byte with the alternate
         * palette.  $80C03B leaves the cursor at OAM word 0 (x/y, tile/attr). */
        bus_write8(0, 0x2102, 1);
        bus_write8(0, 0x2104, 0);
        bus_write8(0, 0x2104, (uint8_t)(0x30 | (red_pal << 1)));
    }
}

/* Active-cursor character update: use the game's normal movement routine so
 * Jake keeps his run animation and facing.  On the release frame, run one
 * zero-pad movement pass to put him into the idle animation; subsequent idle
 * frames face the mouse cursor via the original path. */
static void sr_df35_wrapper(void) {
    if (mouse_gameplay_active()) {
        /* Movement takes precedence over a queued idle reset (e.g. exiting
         * aim mode while a direction is still held). */
        if (s_idle_anim_pending && s_move_bits) s_idle_anim_pending = false;
        if (s_weapon_anim_pending || s_magic_anim_pending || s_idle_anim_pending) {
            uint8_t *w = bus_get_wram();
            if (w) {
                wwrite16(w, 0x0000, wread16(w, 0x0CDE));
                if (s_weapon_anim_pending) {
                    wwrite16(w, 0x0002, s_weapon_anim_value);
                    s_weapon_anim_pending = false;
                } else if (s_magic_anim_pending) {
                    wwrite16(w, 0x0002, 0x0003);
                    s_magic_anim_pending = false;
                } else {
                    wwrite16(w, 0x0002, 0x0000);
                    s_idle_anim_pending = false;
                }
                gen_80A912();
                return;
            }
        }
        if (s_weapon_mode || s_magic_mode) {
            /* Aiming/firing (or magic targeting) stance: stop any run and face
             * the cursor. */
            if (s_was_moving) {
                s_was_moving = false;
                set_game_dpad(0);
                gen_80DE91();
            } else {
                gen_80DF35();
            }
        } else if (s_move_bits) {
            s_was_moving = true;
            /* $01E6 lags the host pad by one NMI.  Make the movement routine
             * consume this frame's real D-pad state, not the stale copy. */
            set_game_dpad(s_move_bits);
            gen_80DE91();
        } else if (s_was_moving) {
            s_was_moving = false;
            set_game_dpad(0);
            gen_80DE91();
        } else {
            gen_80DF35();
        }
    } else {
        gen_80DF35();
    }
}

/* $81AC79 is the "wait for NMI/VRAM upload to clear $0212" loop used by
 * target-name update work.  When the clock is paused for the extra moving
 * target scan, actually spinning here would hang because no NMI can run;
 * returning immediately queues the upload for the next normal vblank. */
static void sr_81ac79_wrapper(void) {
    if (recomp_clock_paused()) return;
    gen_81AC79();
}

static void sr_81ac6b_wrapper(void) {
    if (recomp_clock_paused()) return;
    gen_81AC6B();
}

static void sr_81ac85_wrapper(void) {
    if (recomp_clock_paused()) return;
    gen_81AC85();
}

static void sr_81ac7f_wrapper(void) {
    if (recomp_clock_paused()) return;
    gen_81AC7F();
}

/* Status-screen jump-table dispatch ($80ECB4 -> JMP ($ECF8,X)).  The field Y
 * button enters the status screen with X=2, which normally selects the Items
 * submenu at $80E53C.  A mouse-wheel-down request instead dispatches to the
 * Magic submenu at $80E658; all other status menu jumps stay untouched. */
static void sr_status_jump_wrapper(void) {
    if (s_mouse_magic_menu_req &&
        s_frame <= s_mouse_magic_menu_frame + 8u) {
        s_mouse_magic_menu_req = false;
        s_mouse_magic_menu_frame = 0;
        func_table_call_jsr(0x80E658u);
        return;
    }
    gen_80ECB4();
}

/* Wrapper around the gameplay input script command ($80DFDE): note that field
 * control is live, then run the original routine. */
static void sr_gameplay_wrapper(void) {
    /* The normal field input script is running again, so any previous
     * scripted Target / Move-to / spell-target selection loop has ended. */
    s_script_targeting = false;
    if (!platform_is_headless()) {
        s_last_gameplay_frame = s_frame;
        s_have_gameplay_frame = true;
    }
    gen_80DFDE();
}

/* $808D0B is the scripted companion "Target" hand-cursor selection loop and
 * $80C6F4 is the "Move to" destination selection loop.  Both run inside the
 * script VM with the normal field input script paused, so flag them while the
 * blocking loop executes to keep the mouse-driven field cursor live. */
static void sr_script_target_select_wrapper(void) {
    s_script_targeting = true;
    s_script_target_frame = s_frame;
    gen_808D0B();
}

static void sr_script_target_select_c9_wrapper(void) {
    s_script_targeting = true;
    s_script_target_frame = s_frame;
    gen_809BC3();
}

static void sr_script_move_destination_wrapper(void) {
    s_script_targeting = true;
    s_script_target_frame = s_frame;
    gen_80C6F4();
}

static void sr_script_move_destination_flag1_wrapper(void) {
    s_script_targeting = true;
    s_script_target_frame = s_frame;
    gen_80C6F9();
}

void sr_mouse_register(void) {
    func_table_register(0x808D0Bu, sr_script_target_select_wrapper);
    func_table_register(0x809BC3u, sr_script_target_select_c9_wrapper);
    func_table_register(0x80C6F4u, sr_script_move_destination_wrapper);
    func_table_register(0x80C6F9u, sr_script_move_destination_flag1_wrapper);
    func_table_register(0x80DFDEu, sr_gameplay_wrapper);
    func_table_register(0x80ECB4u, sr_status_jump_wrapper);
    func_table_register(0x80BE3Du, sr_be3d_wrapper);
    func_table_register(0x80BC8Eu, sr_bc8e_wrapper);
    func_table_register(0x80DF35u, sr_df35_wrapper);
    func_table_register(0x80C03Bu, sr_c03b_wrapper);
    func_table_register(0x81AC79u, sr_81ac79_wrapper);
    func_table_register(0x81AC6Bu, sr_81ac6b_wrapper);
    func_table_register(0x81AC85u, sr_81ac85_wrapper);
    func_table_register(0x81AC7Fu, sr_81ac7f_wrapper);
    func_table_register(0x80F92Du, sr_f92d_wrapper);
    func_table_register(0x80FE33u, sr_fe33_wrapper);
}
