/*
 * SDL2 platform layer — window, renderer, audio output, frame timing,
 * F12 screenshot with toast notification.
 */

#include "snesrecomp/platform.h"
#include "snesrecomp/launcher_screen.h"
#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/runner_hud.h"
#include "snesrecomp/input.h"
#include "snesrecomp/snesrecomp.h"
#include "snesrecomp/log.h"
#include "shader_gl.h"
#include "snes.h"
#include "apu.h"
#include <SDL.h>
#include <limits.h>
#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include "stb_image_write.h"
#include "stb_image.h"
#include "dr_mp3.h"
#include "launcher_font.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#include <commdlg.h>
#define SR_PLATFORM_GETCWD _getcwd
#else
#include <unistd.h>
#define SR_PLATFORM_GETCWD getcwd
#endif

#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

#ifdef SNESRECOMP_HAS_TTF
#include <SDL_ttf.h>
#endif

static SDL_Window   *s_window   = NULL;
static SDL_Renderer *s_renderer = NULL;
static SDL_Texture  *s_texture  = NULL;
static SDL_AudioDeviceID s_audio_dev = 0;
/* Dedicated tiny device for launcher navigation ticks (opened lazily). */
static SDL_AudioDeviceID s_ui_audio_dev = 0;
extern Snes *snesrecomp_get_snes(void);
static uint64_t      s_frame_start = 0;
static int           s_cur_scale  = 6;   /* tracks live window-scale changes */
static int           s_cur_filter = 0;   /* tracks live texture-filter changes */
static int           s_display_mode = SNES_DISPLAY_BORDERLESS;
static int           s_aspect_mode = SNES_ASPECT_STRETCH;
static int           s_integer_scale = 1; /* Options -> Integer Scale toggle */
static int           s_speed = 1;        /* game speed multiplier: 1, 2, or 3 */
static unsigned      s_present_phase = 0;
static int           s_mouse_wheel_steps = 0; /* accumulated wheel notches, +up/-down */
static int           s_mouse_left_clicks = 0; /* left-button presses, +1 each */
static int           s_mouse_right_clicks = 0; /* right-button presses, +1 each */
static int           s_mouse_middle_clicks = 0; /* middle-button presses, +1 each */
static int           s_show_fps = 0;     /* Options -> Show FPS overlay toggle */
static int           s_mouse_aim = 1;    /* Options -> Mouse Aim/controls toggle */
static int           s_wide_view = 1;    /* Options -> Wide View toggle */
static int           s_assault_auto = 1; /* Options -> Assault Auto (AR/AC auto fire) */
static int           s_hdr = 0;          /* Options -> HDR (saturation + deep blacks) */
static int           s_weather = 0;      /* Options -> Weather (rain visuals + sound) */
static int           s_sharpen = 0;      /* Options -> Sharpen toggle */
static int           s_sharpen_level = 30; /* Options -> Sharpen slider (0..100%) */
static int           s_enhanced_music = 1; /* Options -> Enhanced Music (MP3 replacement) */
static int           s_music_volume = 100;  /* Options -> Music Volume (0..100) */
static int           s_sound_volume = 100;  /* Options -> Sound Volume (0..100) */
static int           s_enhanced_sound = 1;  /* Options -> Enhanced Sound (default audio lift + bass) */
static char          s_shader_name[PLATFORM_SHADER_NAME_MAX] = "";
static char          s_shader_error[256] = "";
static int           s_fps_value = 60;
static uint64_t      s_fps_window_start = 0;
static unsigned      s_fps_frames = 0;
static int           s_launcher_scale = 3; /* startup launcher is a normal window */
static bool          s_launcher_requested = false;
static bool          s_launcher_loaded_slot = false;

/* Startup-launcher MP3 stream. Uses the existing SDL audio device; it is only
 * active while the initial launcher is shown (not in-game pause menu). */
static drmp3           s_launcher_music;
static bool            s_launcher_music_open = false;
static bool            s_launcher_music_active = false;
static bool            s_launcher_music_enabled = false;
static char            s_launcher_music_path[1024];
static SDL_AudioStream *s_launcher_music_stream = NULL;
static int             s_launcher_music_channels = 2;
static int16_t         s_launcher_music_in[1024 * 2];
static uint8_t         s_launcher_music_out[32768];

/* Keep the last presented frame so a live filter change can recreate the
 * streaming texture without blanking the paused game behind the menu. */
static uint8_t       s_last_frame[SNES_RENDER_MAX_WIDTH * SNES_RENDER_HEIGHT * 4];
static bool          s_have_last_frame = false;

static int clamp_volume_percent(int v) {
    if (v < 0) return 0;
    if (v > 100) return 100;
    return v;
}

/* The optional ImGui sound menu can control its own Music/Sound sliders; when
 * it is built and enabled its values take precedence, otherwise the custom
 * Options sliders (and smk_config.ini values) are used. */
static int effective_music_volume(void) {
    int v = menu_overlay_get_music_volume();
    return clamp_volume_percent(v >= 0 ? v : s_music_volume);
}

static int effective_sound_volume(void) {
    int v = menu_overlay_get_sound_volume();
    return clamp_volume_percent(v >= 0 ? v : s_sound_volume);
}

static void sync_audio_output_volumes(void) {
    Snes *sn = snesrecomp_get_snes();
    if (sn && sn->apu && sn->apu->dsp)
        dsp_set_audio_volumes(sn->apu->dsp, effective_music_volume(),
                              effective_sound_volume());
}

static void apply_audio_volume_settings(int music_percent, int sound_percent) {
    s_music_volume = clamp_volume_percent(music_percent);
    s_sound_volume = clamp_volume_percent(sound_percent);
    menu_overlay_set_audio_volumes(s_music_volume, s_sound_volume);
    sync_audio_output_volumes();
}

/* Enhanced Sound: a gentle low-shelf bass lift plus a small overall level
 * boost for the original/default SPC game audio (SFX, plus original music
 * when Enhanced Music is off or unmapped).  The enhanced MP3s are mixed after
 * this stage and are not affected.  Parameters are deliberately modest:
 * +1.9 dB overall and +3.8 dB low shelf around 180 Hz. */
#define ENHANCED_SOUND_GAIN       1.25f
#define ENHANCED_SOUND_BASS_GAIN  1.55f
/* one-pole low-pass coefficient at 180 Hz / 32040 Hz = 1 - e^(-2*pi*180/32040) */
#define ENHANCED_SOUND_BASS_ALPHA 0.034683f

static float s_enh_sound_lp[2] = { 0.0f, 0.0f };
static bool  s_enh_sound_filter_on = false;

static int effective_enhanced_sound(void) {
    int v = menu_overlay_get_enhanced_sound();
    return v >= 0 ? (v ? 1 : 0) : s_enhanced_sound;
}

static void enhanced_sound_reset_filter(void) {
    s_enh_sound_lp[0] = 0.0f;
    s_enh_sound_lp[1] = 0.0f;
}

static void apply_enhanced_sound_setting(int enabled) {
    s_enhanced_sound = enabled ? 1 : 0;
    menu_overlay_set_enhanced_sound(s_enhanced_sound);
}

static void enhanced_sound_process(const int16_t *in, int16_t *out, int frames) {
    const float bass_add = ENHANCED_SOUND_BASS_GAIN - 1.0f;
    for (int i = 0; i < frames; i++) {
        for (int ch = 0; ch < 2; ch++) {
            float x = (float)in[i * 2 + ch];
            float lp = s_enh_sound_lp[ch] +
                       ENHANCED_SOUND_BASS_ALPHA * (x - s_enh_sound_lp[ch]);
            s_enh_sound_lp[ch] = lp;
            float y = (x + bass_add * lp) * ENHANCED_SOUND_GAIN;
            int v = (int)(y >= 0.0f ? y + 0.5f : y - 0.5f);
            if (v > 32767) v = 32767;
            else if (v < -32768) v = -32768;
            out[i * 2 + ch] = (int16_t)v;
        }
    }
}

/* Temporary per-playthrough SFX tweaks (Options -> Enhanced Sound).
 *
 * All stock SFX requests are delivered to the SPC driver as command 0x05 with
 * a 16-bit SFX-table index in the low byte.  The driver reads pitch bytes +2/+3
 * from its 16-byte ARAM SFX entry and the positioned L/R volume from ARAM
 * $29/$2A (written by command 0x06 just before command 0x05).  For one single
 * playthrough we can scale the entry pitch down and the positioned L/R volume
 * up, then restore both before the next command is delivered (its handshake
 * echo proves the previous command has already been consumed). */
static bool     s_sfx_tweak_active = false;
static uint16_t s_sfx_tweak_pitch_addr = 0;
static uint8_t  s_sfx_tweak_pitch_lo = 0;
static uint8_t  s_sfx_tweak_pitch_hi = 0;
static uint8_t  s_sfx_tweak_vol_l = 0;
static uint8_t  s_sfx_tweak_vol_r = 0;

static void enhanced_sfx_tweak_restore(void) {
    if (!s_sfx_tweak_active) return;
    Snes *sn = snesrecomp_get_snes();
    if (sn && sn->apu && s_sfx_tweak_pitch_addr >= 2u) {
        sn->apu->ram[s_sfx_tweak_pitch_addr] = s_sfx_tweak_pitch_lo;
        sn->apu->ram[s_sfx_tweak_pitch_addr + 1u] = s_sfx_tweak_pitch_hi;
        sn->apu->ram[0x29] = s_sfx_tweak_vol_l;
        sn->apu->ram[0x2A] = s_sfx_tweak_vol_r;
    }
    s_sfx_tweak_active = false;
}

static void enhanced_sfx_tweak_apply(int sfx_id, uint32_t pitch_num,
                                     uint32_t pitch_den, uint32_t vol_num,
                                     uint32_t vol_den) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->apu) return;
    uint8_t *aram = sn->apu->ram;
    uint16_t table = (uint16_t)(aram[0x19] | ((uint16_t)aram[0x1A] << 8));
    uint32_t entry = (uint32_t)table + (uint32_t)sfx_id * 16u;
    if (entry + 4u > 0x10000u) return;

    uint8_t lo = aram[entry + 2u];
    uint8_t hi = aram[entry + 3u];
    uint16_t pitch = (uint16_t)(lo | ((uint16_t)hi << 8));
    uint16_t deeper = (uint16_t)(((uint32_t)pitch * pitch_num) / pitch_den);
    if (deeper == 0u) deeper = 1u;
    s_sfx_tweak_pitch_addr = (uint16_t)(entry + 2u);
    s_sfx_tweak_pitch_lo = lo;
    s_sfx_tweak_pitch_hi = hi;
    aram[entry + 2u] = (uint8_t)(deeper & 0xFFu);
    aram[entry + 3u] = (uint8_t)(deeper >> 8);

    uint8_t l = aram[0x29];
    uint8_t r = aram[0x2A];
    s_sfx_tweak_vol_l = l;
    s_sfx_tweak_vol_r = r;
    uint32_t nl = ((uint32_t)l * vol_num) / vol_den;
    uint32_t nr = ((uint32_t)r * vol_num) / vol_den;
    if (nl > 0x7Fu) nl = 0x7Fu;
    if (nr > 0x7Fu) nr = 0x7Fu;
    if (nl < l) nl = l;
    if (nr < r) nr = r;
    aram[0x29] = (uint8_t)nl;
    aram[0x2A] = (uint8_t)nr;
    s_sfx_tweak_active = true;
}

/* Enemy death sound profiles: all standard enemy deaths share the scripted
 * SPC death effect (script sound index 0x0A -> mapped SPC entry 0x0C).  The
 * game layer marks Orc/Troll corpse spawns so this host layer can make only
 * those enemies' death sound playthroughs louder and/or deeper:
 *   - Orc:   pitch -20% (~4 semitones), positioned L/R volume +1.5x.
 *   - Troll: pitch -50% (one octave / ~12 semitones), positioned L/R volume +1.75x
 *            (a bit louder and much deeper than Orcs). */
#define ENEMY_DEATH_SFX_ID            0x0Cu
#define ENEMY_DEATH_PROFILE_ORC       1u
#define ENEMY_DEATH_PROFILE_TROLL     2u
#define ORC_DEATH_PITCH_NUM           4u
#define ORC_DEATH_PITCH_DEN           5u
#define ORC_DEATH_VOL_NUM             3u
#define ORC_DEATH_VOL_DEN             2u
#define TROLL_DEATH_PITCH_NUM         1u
#define TROLL_DEATH_PITCH_DEN         2u
#define TROLL_DEATH_VOL_NUM           7u
#define TROLL_DEATH_VOL_DEN           4u

static void enemy_death_sound_apply(int sfx_id, uint8_t profile) {
    uint32_t pitch_num, pitch_den, vol_num, vol_den;
    if (profile == ENEMY_DEATH_PROFILE_ORC) {
        pitch_num = ORC_DEATH_PITCH_NUM;
        pitch_den = ORC_DEATH_PITCH_DEN;
        vol_num = ORC_DEATH_VOL_NUM;
        vol_den = ORC_DEATH_VOL_DEN;
    } else if (profile == ENEMY_DEATH_PROFILE_TROLL) {
        pitch_num = TROLL_DEATH_PITCH_NUM;
        pitch_den = TROLL_DEATH_PITCH_DEN;
        vol_num = TROLL_DEATH_VOL_NUM;
        vol_den = TROLL_DEATH_VOL_DEN;
    } else {
        return;
    }
    enhanced_sfx_tweak_apply(sfx_id, pitch_num, pitch_den, vol_num, vol_den);
}

/* Gunshot sound profiles (Options -> Enhanced Sound).  The game layer marks
 * every firearm shot with its stock weapon damage byte and item kind; the
 * three mapped SPC firearm entries (heavy class 0, light/pistol class 6,
 * automatic class 1) get a base profile scaled by damage, plus per-weapon
 * modifiers for the Uzi and the pistol family so stronger guns sound heavier
 * while same-damage pistols sound distinct.  Damage 3 gets a light lift;
 * damage 20 (AS-7 Assault Cannon) gets the full deep/loud profile. */
#define GUN_SOUND_SFX_LIGHT           0x07u
#define GUN_SOUND_SFX_HEAVY           0x06u
#define GUN_SOUND_SFX_AUTO            0x24u
#define GUN_SOUND_DAMAGE_MIN          3u
#define GUN_SOUND_DAMAGE_MAX          20u

/* Weapon kind IDs from the item kind table ($8C:EFB0 entries); the game layer
 * resolves these from the firing runner's equipment row.  Special per-weapon
 * profiles give the Uzi a brighter/less-bassy sound and spread the pistols
 * across distinct characters while keeping the damage-scaled base curve. */
#define GUN_KIND_BERETTA              0x00A8u
#define GUN_KIND_VIPER                0x00A9u
#define GUN_KIND_ZIPGUN               0x00B6u
#define GUN_KIND_FICHETTI             0x00CCu
#define GUN_KIND_WARHAWK              0x00CDu
#define GUN_KIND_UZI                  0x00EEu
#define GUN_KIND_COLT_L36             0x0112u

static bool gun_sound_is_id(int sfx_id) {
    return sfx_id == GUN_SOUND_SFX_LIGHT || sfx_id == GUN_SOUND_SFX_HEAVY ||
           sfx_id == GUN_SOUND_SFX_AUTO;
}

/* SMK_GUN_SOUND=1/0 forces the gunshot profile on/off (including headless
 * diagnostics); by default it follows Enhanced Sound in live play only so
 * scripted parity runs remain unchanged. */
static int effective_gun_sound(void) {
    const char *ev = getenv("SMK_GUN_SOUND");
    if (ev && *ev) return atoi(ev) != 0 ? 1 : 0;
    return (!platform_is_headless() && effective_enhanced_sound()) ? 1 : 0;
}

static void gun_sound_apply(int sfx_id, uint16_t weapon_kind, uint8_t damage) {
    uint32_t d = damage;
    if (d < GUN_SOUND_DAMAGE_MIN) d = GUN_SOUND_DAMAGE_MIN;
    if (d > GUN_SOUND_DAMAGE_MAX) d = GUN_SOUND_DAMAGE_MAX;
    uint32_t t = d - GUN_SOUND_DAMAGE_MIN;
    /* Base curve: pitch 0.93x at damage 3 down to 0.68x at damage 20;
     * positioned volume 1.20x at damage 3 up to 1.80x at damage 20. */
    uint32_t base_pitch = 15810u - 250u * t;  /* / 17000 */
    uint32_t base_vol = 20400u + 600u * t;    /* / 17000 */
    /* Per-weapon character modifiers (percent of the base curve). */
    uint32_t pitch_pct = 100u, vol_pct = 100u;
    switch (weapon_kind) {
        case GUN_KIND_UZI:
            /* Uzi: tighter/brighter SMG -- almost stock pitch (no deep bass),
             * slightly reduced volume lift; damage 8 gives ~1.01x / 1.32x. */
            pitch_pct = 118u; vol_pct = 96u;
            break;
        case GUN_KIND_BERETTA:
            /* Standard small pistol baseline (damage 3: 0.93x / 1.20x). */
            pitch_pct = 100u; vol_pct = 100u;
            break;
        case GUN_KIND_ZIPGUN:
            /* Cheap improvised gun: brighter and lighter (damage 3: ~1.07x / 1.08x). */
            pitch_pct = 115u; vol_pct = 90u;
            break;
        case GUN_KIND_COLT_L36:
            /* Compact pistol: slightly deeper and a touch stronger than Beretta
             * (damage 3: ~0.89x / 1.26x). */
            pitch_pct = 96u; vol_pct = 105u;
            break;
        case GUN_KIND_FICHETTI:
            /* Snappy light pistol: brighter and a little louder than Beretta
             * (damage 4: ~0.97x / 1.28x). */
            pitch_pct = 106u; vol_pct = 104u;
            break;
        case GUN_KIND_VIPER:
            /* Heavy-class pistol: deeper and noticeably stronger than Fichetti
             * (damage 4: ~0.86x / 1.46x). */
            pitch_pct = 94u; vol_pct = 118u;
            break;
        case GUN_KIND_WARHAWK:
            /* Big-bore pistol: deepest and loudest pistol profile
             * (damage 6: ~0.80x / 1.63x). */
            pitch_pct = 90u; vol_pct = 125u;
            break;
        default:
            /* T-250, HK 277, AS-7, and any unknown firearm: pure damage curve. */
            break;
    }
    uint32_t pitch_num = base_pitch * pitch_pct;
    uint32_t vol_num = base_vol * vol_pct;
    uint32_t den = 17000u * 100u;
    enhanced_sfx_tweak_apply(sfx_id, pitch_num, den, vol_num, den);
}

const char *platform_asset_path(const char *relative, char *out, size_t out_size) {
    if (!relative || !*relative || !out || out_size == 0) return NULL;
    FILE *f = fopen(relative, "rb");
    if (f) {
        fclose(f);
        snprintf(out, out_size, "%s", relative);
        return out;
    }
    char *base = SDL_GetBasePath();
    if (base) {
        int n = snprintf(out, out_size, "%s%s", base, relative);
        if (n > 0 && (size_t)n < out_size) {
            f = fopen(out, "rb");
            if (f) { fclose(f); SDL_free(base); return out; }
        }
        n = snprintf(out, out_size, "%s../%s", base, relative);
        if (n > 0 && (size_t)n < out_size) {
            f = fopen(out, "rb");
            if (f) { fclose(f); SDL_free(base); return out; }
        }
        SDL_free(base);
    }
    return NULL;
}

static bool dir_has_game_marker(const char *dir) {
    if (!dir || !*dir) return false;
    static const char *const markers[] = {
        "enhanced", "extracted_data", "smk_config.ini", NULL
    };
    struct stat st;
    for (int i = 0; markers[i]; i++) {
        char p[PATH_MAX];
        int n = snprintf(p, sizeof(p), "%s/%s", dir, markers[i]);
        if (n > 0 && (size_t)n < sizeof(p) && stat(p, &st) == 0)
            return true;
    }
    return false;
}

static void trim_trailing_seps(char *p) {
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\'))
        p[--n] = '\0';
}

const char *platform_game_dir(char *out, size_t out_size) {
    if (!out || out_size == 0) return NULL;

    /* Always resolve the game directory from the executable itself so saves
     * never follow the caller's current working directory or another game
     * folder.  Repository builds live in <root>/build, so also check the
     * executable's parent for the game markers. */
    char cwd[PATH_MAX];
    const bool have_cwd = SR_PLATFORM_GETCWD(cwd, sizeof(cwd)) != NULL;
    char *base = SDL_GetBasePath();
    if (base) {
        char exe_dir[PATH_MAX];
        snprintf(exe_dir, sizeof(exe_dir), "%s", base);
        SDL_free(base);
        trim_trailing_seps(exe_dir);
        if (dir_has_game_marker(exe_dir)) {
            snprintf(out, out_size, "%s", exe_dir);
            return out;
        }
        /* Repository builds live in <root>/build; package builds are at root. */
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", exe_dir);
        char *slash = strrchr(parent, '/');
#ifdef _WIN32
        char *bslash = strrchr(parent, '\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
        if (slash && slash != parent) {
            *slash = '\0';
            if (dir_has_game_marker(parent)) {
                snprintf(out, out_size, "%s", parent);
                return out;
            }
        }
        snprintf(out, out_size, "%s", exe_dir);
        return out;
    }

    if (have_cwd && cwd[0]) {
        trim_trailing_seps(cwd);
        snprintf(out, out_size, "%s", cwd);
        return out;
    }
    snprintf(out, out_size, ".");
    return out;
}

static bool platform_asset_dir(const char *relative, char *out, size_t out_size) {
    if (!relative || !*relative || !out || out_size == 0) return false;
    struct stat st;
    if (stat(relative, &st) == 0 && S_ISDIR(st.st_mode)) {
        int n = snprintf(out, out_size, "%s", relative);
        return n > 0 && (size_t)n < out_size;
    }
    char *base = SDL_GetBasePath();
    if (base) {
        int n = snprintf(out, out_size, "%s%s", base, relative);
        if (n > 0 && (size_t)n < out_size &&
            stat(out, &st) == 0 && S_ISDIR(st.st_mode)) {
            SDL_free(base);
            return true;
        }
        n = snprintf(out, out_size, "%s../%s", base, relative);
        if (n > 0 && (size_t)n < out_size &&
            stat(out, &st) == 0 && S_ISDIR(st.st_mode)) {
            SDL_free(base);
            return true;
        }
        SDL_free(base);
    }
    return false;
}

static bool shader_file_name(const char *name) {
    size_t n = strlen(name);
    if (n >= 5 && !strcasecmp(name + n - 5, ".glsl")) return true;
    if (n >= 5 && !strcasecmp(name + n - 5, ".frag")) return true;
    if (n >= 6 && !strcasecmp(name + n - 6, ".glslp")) return true;
    return false;
}

static int shader_name_cmp(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static int shader_dir_add(const char *dir_path, const char *prefix,
                          char names[][PLATFORM_SHADER_NAME_MAX], int count,
                          int max, bool presets_only) {
    DIR *d = opendir(dir_path);
    if (!d) return count;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL && count < max) {
        if (ent->d_name[0] == '.') continue;
        if (presets_only) {
            size_t n = strlen(ent->d_name);
            if (n < 6 || strcasecmp(ent->d_name + n - 6, ".glslp")) continue;
        } else if (!shader_file_name(ent->d_name)) {
            continue;
        }
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        char rel[PATH_MAX];
        int rn = prefix && *prefix
            ? snprintf(rel, sizeof(rel), "%s/%s", prefix, ent->d_name)
            : snprintf(rel, sizeof(rel), "%s", ent->d_name);
        if (rn <= 0 || (size_t)rn >= sizeof(rel) ||
            (size_t)rn >= PLATFORM_SHADER_NAME_MAX)
            continue;
        bool dup = false;
        for (int i = 0; i < count; i++)
            if (!strcasecmp(names[i], rel)) { dup = true; break; }
        if (!dup)
            snprintf(names[count++], PLATFORM_SHADER_NAME_MAX, "%s", rel);
    }
    closedir(d);
    return count;
}

int platform_shader_list(char names[][PLATFORM_SHADER_NAME_MAX], int max) {
    if (!names || max <= 0) return 0;
    char dir_path[PATH_MAX];
    if (!platform_asset_dir("shaders", dir_path, sizeof(dir_path))) return 0;
    int count = 0;
    count = shader_dir_add(dir_path, "", names, count, max, false);
    char presets_path[PATH_MAX];
    int n = snprintf(presets_path, sizeof(presets_path), "%s/presets", dir_path);
    if (n > 0 && (size_t)n < sizeof(presets_path))
        count = shader_dir_add(presets_path, "presets", names, count, max, true);
    if (count > 1) qsort(names, (size_t)count, PLATFORM_SHADER_NAME_MAX,
                         shader_name_cmp);
    return count;
}

const char *platform_shader_path(const char *name, char *out, size_t out_size) {
    if (!name || !*name || !out || out_size == 0) return NULL;
    if (name[0] == '/' || name[0] == '\\' || strchr(name, '\\') ||
        strstr(name, ".."))
        return NULL;
    char rel[PATH_MAX];
    int n = snprintf(rel, sizeof(rel), "shaders/%s", name);
    if (n <= 0 || (size_t)n >= sizeof(rel)) return NULL;
    return platform_asset_path(rel, out, out_size);
}

bool platform_shader_available(void) {
    return shader_gl_available();
}

static void launcher_music_close(void) {
    if (s_launcher_music_stream) {
        SDL_AudioStreamClear(s_launcher_music_stream);
        SDL_FreeAudioStream(s_launcher_music_stream);
        s_launcher_music_stream = NULL;
    }
    if (s_launcher_music_open) {
        drmp3_uninit(&s_launcher_music);
        s_launcher_music_open = false;
    }
    s_launcher_music_active = false;
    s_launcher_music_enabled = false;
    s_launcher_music_path[0] = '\0';
}

void platform_launcher_music_stop(void) {
    if (s_launcher_music_active && s_audio_dev > 0)
        SDL_ClearQueuedAudio(s_audio_dev);
    launcher_music_close();
}

bool platform_launcher_music_start(const char *path) {
    platform_launcher_music_stop();
    if (!path || !*path || s_audio_dev <= 0) return false;
    char resolved[sizeof(s_launcher_music_path)];
    if (!platform_asset_path(path, resolved, sizeof(resolved))) return false;
    snprintf(s_launcher_music_path, sizeof(s_launcher_music_path), "%s", resolved);
    if (!drmp3_init_file(&s_launcher_music, resolved, NULL)) {
        s_launcher_music_path[0] = '\0';
        return false;
    }
    s_launcher_music_open = true;
    s_launcher_music_channels = (int)s_launcher_music.channels;
    if (s_launcher_music_channels < 1 || s_launcher_music_channels > 2) {
        launcher_music_close();
        return false;
    }
    s_launcher_music_stream = SDL_NewAudioStream(
        AUDIO_S16, (Uint8)s_launcher_music_channels, s_launcher_music.sampleRate,
        AUDIO_S16, 2, 32040);
    if (!s_launcher_music_stream) {
        launcher_music_close();
        return false;
    }
    s_launcher_music_active = true;
    s_launcher_music_enabled = true;
    SDL_ClearQueuedAudio(s_audio_dev);
    SDL_PauseAudioDevice(s_audio_dev, 0);
    platform_launcher_music_pump();
    return true;
}

void platform_launcher_music_set_enabled(bool enabled) {
    s_launcher_music_enabled = enabled;
    if (!s_launcher_music_active || !s_launcher_music_stream) return;
    if (!enabled) {
        if (s_audio_dev > 0) SDL_ClearQueuedAudio(s_audio_dev);
        SDL_AudioStreamClear(s_launcher_music_stream);
    } else {
        platform_launcher_music_pump();
    }
}

bool platform_launcher_music_enabled(void) {
    return s_launcher_music_active && s_launcher_music_enabled;
}

void platform_launcher_ui_move_sound(void) {
    if (platform_is_headless()) return;
    int volume = effective_sound_volume();
    if (volume <= 0) return;
    Uint32 now = SDL_GetTicks();
    static Uint32 last_tick;
    static bool have_tick;
    /* Keyboard repeats / fast mouse sweeps should not turn into a buzz. */
    if (have_tick && (Uint32)(now - last_tick) < 22u) return;
    have_tick = true;
    last_tick = now;
    if (s_ui_audio_dev == 0) {
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = 32040;
        want.format = AUDIO_S16;
        want.channels = 2;
        want.samples = 256;
        want.callback = NULL;
        s_ui_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);
        if (s_ui_audio_dev == 0) return;
    }
    /* Soft 22 ms sine tick: quick attack, fast exponential decay, pitch
     * slightly above a menu click so it reads as a small UI confirmation. */
    enum { UI_SOUND_FRAMES = 705 }; /* ~22 ms at 32040 Hz */
    int16_t pcm[UI_SOUND_FRAMES * 2];
    const float rate = 32040.0f;
    const float two_pi = 6.28318530718f;
    float amp = 1500.0f * (float)volume / 100.0f;
    for (int i = 0; i < UI_SOUND_FRAMES; i++) {
        float t = (float)i / rate;
        float attack = t < 0.0015f ? t / 0.0015f : 1.0f;
        float env = attack * expf(-t / 0.0060f);
        int remaining = UI_SOUND_FRAMES - i;
        if (remaining < 96) env *= (float)remaining / 96.0f;
        float s = sinf(two_pi * 740.0f * t) +
                  0.16f * sinf(two_pi * 1480.0f * t);
        int16_t v = (int16_t)(s * env * amp);
        pcm[i * 2] = v;
        pcm[i * 2 + 1] = v;
    }
    SDL_ClearQueuedAudio(s_ui_audio_dev);
    SDL_QueueAudio(s_ui_audio_dev, pcm, (Uint32)sizeof(pcm));
    SDL_PauseAudioDevice(s_ui_audio_dev, 0);
}

void platform_launcher_music_pump(void) {
    if (!s_launcher_music_active || !s_launcher_music_enabled ||
        !s_launcher_music_stream || !s_launcher_music_open ||
        s_audio_dev <= 0) return;
    /* Keep ~0.3 s queued; the launcher loop calls pump() each frame. */
    const Uint32 target_bytes = (Uint32)(32040u * 4u * 30u / 100u);
    Uint32 queued = SDL_GetQueuedAudioSize(s_audio_dev);
    for (int guard = 0; queued < target_bytes && guard < 16; guard++) {
        int avail = SDL_AudioStreamAvailable(s_launcher_music_stream);
        if (avail > 0) {
            int want = (int)(target_bytes - queued);
            if (want > (int)sizeof(s_launcher_music_out))
                want = (int)sizeof(s_launcher_music_out);
            if (want > avail) want = avail;
            want &= ~3;
            if (want > 0) {
                int got = SDL_AudioStreamGet(s_launcher_music_stream,
                                             s_launcher_music_out, want);
                if (got > 0) {
                    int gain = (effective_music_volume() * 256 + 50) / 100;
                    if (gain < 256) {
                        int16_t *pcm = (int16_t *)s_launcher_music_out;
                        int samples = got / 2;
                        for (int i = 0; i < samples; i += 2) {
                            pcm[i] = (int16_t)((pcm[i] * gain) >> 8);
                            pcm[i + 1] = (int16_t)((pcm[i + 1] * gain) >> 8);
                        }
                    }
                    SDL_QueueAudio(s_audio_dev, s_launcher_music_out, (Uint32)got);
                    queued += (Uint32)got;
                }
            }
            if (queued >= target_bytes) break;
        }

        drmp3_uint64 frames = drmp3_read_pcm_frames_s16(
            &s_launcher_music, 1024, (drmp3_int16 *)s_launcher_music_in);
        if (frames == 0) {
            /* Loop the startup theme. */
            drmp3_uninit(&s_launcher_music);
            s_launcher_music_open = false;
            if (!drmp3_init_file(&s_launcher_music, s_launcher_music_path, NULL)) {
                s_launcher_music_active = false;
                break;
            }
            s_launcher_music_open = true;
            frames = drmp3_read_pcm_frames_s16(
                &s_launcher_music, 1024, (drmp3_int16 *)s_launcher_music_in);
            if (frames == 0) {
                s_launcher_music_active = false;
                break;
            }
        }
        int bytes = (int)(frames * (drmp3_uint64)s_launcher_music_channels *
                          sizeof(drmp3_int16));
        if (SDL_AudioStreamPut(s_launcher_music_stream,
                               s_launcher_music_in, bytes) != 0) {
            s_launcher_music_active = false;
            break;
        }
    }
}

/* Persistent game/launcher settings shared with the ImGui overlay's
 * smk_config.ini (other keys such as controller bindings are preserved). */
#define GAME_CONFIG_PATH "smk_config.ini"

static const char *config_line_value(const char *line, char *key, size_t key_sz) {
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '#' || *line == '\r' || *line == '\n' || !*line) return NULL;
    const char *eq = strchr(line, '=');
    if (!eq) return NULL;
    size_t n = (size_t)(eq - line);
    while (n > 0 && (line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
    if (n == 0 || n >= key_sz) return NULL;
    memcpy(key, line, n);
    key[n] = '\0';
    return eq + 1;
}

static void config_load_graphics(void) {
    FILE *f = fopen(GAME_CONFIG_PATH, "r");
    if (!f) return;
    char line[256], key[80];
    while (fgets(line, sizeof(line), f)) {
        const char *value = config_line_value(line, key, sizeof(key));
        if (!value) continue;
        if (!strcmp(key, "shader")) {
            while (*value == ' ' || *value == '\t') value++;
            snprintf(s_shader_name, sizeof(s_shader_name), "%.*s",
                     (int)strcspn(value, "\r\n \t"), value);
            if (!strcasecmp(s_shader_name, "none")) s_shader_name[0] = '\0';
            continue;
        }
        int n = 0;
        if (sscanf(value, "%d", &n) != 1) continue;
        if (!strcmp(key, "scale")) s_cur_scale = n;
        else if (!strcmp(key, "filter")) s_cur_filter = n;
        else if (!strcmp(key, "display_mode")) s_display_mode = n;
        else if (!strcmp(key, "aspect_mode")) s_aspect_mode = n;
        else if (!strcmp(key, "integer_scale")) s_integer_scale = n ? 1 : 0;
        else if (!strcmp(key, "show_fps")) s_show_fps = n ? 1 : 0;
        else if (!strcmp(key, "mouse_aim")) s_mouse_aim = n ? 1 : 0;
        else if (!strcmp(key, "wide_view")) s_wide_view = n ? 1 : 0;
        else if (!strcmp(key, "assault_auto")) s_assault_auto = n ? 1 : 0;
        else if (!strcmp(key, "hdr")) s_hdr = n ? 1 : 0;
        else if (!strcmp(key, "weather")) s_weather = n ? 1 : 0;
        else if (!strcmp(key, "sharpen")) s_sharpen = n ? 1 : 0;
        else if (!strcmp(key, "sharpen_level")) s_sharpen_level = n;
        else if (!strcmp(key, "enhanced_music")) s_enhanced_music = n ? 1 : 0;
        else if (!strcmp(key, "music_volume")) s_music_volume = n;
        else if (!strcmp(key, "sound_volume")) s_sound_volume = n;
        else if (!strcmp(key, "enhanced_sound")) s_enhanced_sound = n ? 1 : 0;
    }
    fclose(f);

    if (s_cur_scale < 1) s_cur_scale = 1;
    if (s_cur_scale > 6) s_cur_scale = 6;
    if (s_cur_filter != 0 && s_cur_filter != 1) s_cur_filter = 0;
    if (s_show_fps) s_show_fps = 1;
    s_mouse_aim = s_mouse_aim ? 1 : 0;
    s_wide_view = s_wide_view ? 1 : 0;
    s_assault_auto = s_assault_auto ? 1 : 0;
    s_hdr = s_hdr ? 1 : 0;
    s_weather = s_weather ? 1 : 0;
    s_sharpen = s_sharpen ? 1 : 0;
    if (s_sharpen_level < 0) s_sharpen_level = 0;
    if (s_sharpen_level > 100) s_sharpen_level = 100;
    s_enhanced_music = s_enhanced_music ? 1 : 0;
    s_enhanced_sound = s_enhanced_sound ? 1 : 0;
    s_music_volume = clamp_volume_percent(s_music_volume);
    s_sound_volume = clamp_volume_percent(s_sound_volume);
    s_integer_scale = s_integer_scale ? 1 : 0;
    if (s_display_mode < SNES_DISPLAY_BORDERLESS ||
        s_display_mode > SNES_DISPLAY_WINDOWED)
        s_display_mode = SNES_DISPLAY_BORDERLESS;
    if (s_aspect_mode < SNES_ASPECT_8_7 ||
        s_aspect_mode > SNES_ASPECT_STRETCH)
        s_aspect_mode = SNES_ASPECT_STRETCH;
}

static void config_save_graphics(void) {
    const char *tmp_path = GAME_CONFIG_PATH ".tmp";
    FILE *in = fopen(GAME_CONFIG_PATH, "r");
    FILE *out = fopen(tmp_path, "w");
    if (!out) {
        SR_LOG_WARN("config: could not open %s for writing", tmp_path);
        if (in) fclose(in);
        return;
    }

    bool seen_scale = false, seen_filter = false;
    bool seen_display = false, seen_aspect = false, seen_fps = false;
    bool seen_mouse = false, seen_wide = false, seen_shader = false;
    bool seen_assault = false;
    bool seen_hdr = false;
    bool seen_weather = false;
    bool seen_sharpen = false, seen_sharpen_level = false;
    bool seen_enhanced = false;
    bool seen_enhanced_sound = false;
    bool seen_music = false, seen_sound = false;
    bool seen_integer = false;
    if (!in) {
        fprintf(out, "# Shadowrun SNES game settings\n");
    } else {
        char line[256], key[80];
        while (fgets(line, sizeof(line), in)) {
            const char *value = config_line_value(line, key, sizeof(key));
            bool ours = false;
            if (value) {
                if (!strcmp(key, "scale") && !seen_scale) {
                    fprintf(out, "scale=%d\n", s_cur_scale);
                    seen_scale = ours = true;
                } else if (!strcmp(key, "filter") && !seen_filter) {
                    fprintf(out, "filter=%d\n", s_cur_filter);
                    seen_filter = ours = true;
                } else if (!strcmp(key, "display_mode") && !seen_display) {
                    fprintf(out, "display_mode=%d\n", s_display_mode);
                    seen_display = ours = true;
                } else if (!strcmp(key, "aspect_mode") && !seen_aspect) {
                    fprintf(out, "aspect_mode=%d\n", s_aspect_mode);
                    seen_aspect = ours = true;
                } else if (!strcmp(key, "integer_scale") && !seen_integer) {
                    fprintf(out, "integer_scale=%d\n", s_integer_scale);
                    seen_integer = ours = true;
                } else if (!strcmp(key, "show_fps") && !seen_fps) {
                    fprintf(out, "show_fps=%d\n", s_show_fps);
                    seen_fps = ours = true;
                } else if (!strcmp(key, "mouse_aim") && !seen_mouse) {
                    fprintf(out, "mouse_aim=%d\n", s_mouse_aim);
                    seen_mouse = ours = true;
                } else if (!strcmp(key, "wide_view") && !seen_wide) {
                    fprintf(out, "wide_view=%d\n", s_wide_view);
                    seen_wide = ours = true;
                } else if (!strcmp(key, "assault_auto") && !seen_assault) {
                    fprintf(out, "assault_auto=%d\n", s_assault_auto);
                    seen_assault = ours = true;
                } else if (!strcmp(key, "shader") && !seen_shader) {
                    fprintf(out, "shader=%s\n",
                            s_shader_name[0] ? s_shader_name : "none");
                    seen_shader = ours = true;
                } else if (!strcmp(key, "hdr") && !seen_hdr) {
                    fprintf(out, "hdr=%d\n", s_hdr);
                    seen_hdr = ours = true;
                } else if (!strcmp(key, "weather") && !seen_weather) {
                    fprintf(out, "weather=%d\n", s_weather);
                    seen_weather = ours = true;
                } else if (!strcmp(key, "sharpen") && !seen_sharpen) {
                    fprintf(out, "sharpen=%d\n", s_sharpen);
                    seen_sharpen = ours = true;
                } else if (!strcmp(key, "sharpen_level") && !seen_sharpen_level) {
                    fprintf(out, "sharpen_level=%d\n", s_sharpen_level);
                    seen_sharpen_level = ours = true;
                } else if (!strcmp(key, "enhanced_music") && !seen_enhanced) {
                    fprintf(out, "enhanced_music=%d\n", s_enhanced_music);
                    seen_enhanced = ours = true;
                } else if (!strcmp(key, "enhanced_sound") && !seen_enhanced_sound) {
                    fprintf(out, "enhanced_sound=%d\n", s_enhanced_sound);
                    seen_enhanced_sound = ours = true;
                } else if (!strcmp(key, "music_volume") && !seen_music) {
                    fprintf(out, "music_volume=%d\n", s_music_volume);
                    seen_music = ours = true;
                } else if (!strcmp(key, "sound_volume") && !seen_sound) {
                    fprintf(out, "sound_volume=%d\n", s_sound_volume);
                    seen_sound = ours = true;
                } else if (!strcmp(key, "scale") || !strcmp(key, "filter") ||
                           !strcmp(key, "display_mode") ||
                           !strcmp(key, "aspect_mode") ||
                           !strcmp(key, "integer_scale") ||
                           !strcmp(key, "show_fps") ||
                           !strcmp(key, "mouse_aim") ||
                           !strcmp(key, "wide_view") ||
                           !strcmp(key, "assault_auto") ||
                           !strcmp(key, "shader") ||
                           !strcmp(key, "hdr") ||
                           !strcmp(key, "weather") ||
                           !strcmp(key, "sharpen") ||
                           !strcmp(key, "sharpen_level") ||
                           !strcmp(key, "enhanced_music") ||
                           !strcmp(key, "enhanced_sound") ||
                           !strcmp(key, "music_volume") ||
                           !strcmp(key, "sound_volume") ||
                           !strcmp(key, "speed")) {
                    /* Drop duplicate/legacy copies of our keys (speed is
                     * intentionally non-persistent). */
                    ours = true;
                }
            }
            if (!ours) {
                fputs(line, out);
                size_t len = strlen(line);
                if (len == 0 || line[len - 1] != '\n') fputc('\n', out);
            }
        }
        fclose(in);
    }
    if (!seen_scale)   fprintf(out, "scale=%d\n", s_cur_scale);
    if (!seen_filter)  fprintf(out, "filter=%d\n", s_cur_filter);
    if (!seen_display) fprintf(out, "display_mode=%d\n", s_display_mode);
    if (!seen_aspect)  fprintf(out, "aspect_mode=%d\n", s_aspect_mode);
    if (!seen_integer) fprintf(out, "integer_scale=%d\n", s_integer_scale);
    if (!seen_fps)     fprintf(out, "show_fps=%d\n", s_show_fps);
    if (!seen_mouse)   fprintf(out, "mouse_aim=%d\n", s_mouse_aim);
    if (!seen_wide)    fprintf(out, "wide_view=%d\n", s_wide_view);
    if (!seen_assault) fprintf(out, "assault_auto=%d\n", s_assault_auto);
    if (!seen_shader)  fprintf(out, "shader=%s\n",
                               s_shader_name[0] ? s_shader_name : "none");
    if (!seen_hdr)     fprintf(out, "hdr=%d\n", s_hdr);
    if (!seen_weather) fprintf(out, "weather=%d\n", s_weather);
    if (!seen_sharpen) fprintf(out, "sharpen=%d\n", s_sharpen);
    if (!seen_sharpen_level) fprintf(out, "sharpen_level=%d\n", s_sharpen_level);
    if (!seen_enhanced) fprintf(out, "enhanced_music=%d\n", s_enhanced_music);
    if (!seen_enhanced_sound) fprintf(out, "enhanced_sound=%d\n", s_enhanced_sound);
    if (!seen_music) fprintf(out, "music_volume=%d\n", s_music_volume);
    if (!seen_sound) fprintf(out, "sound_volume=%d\n", s_sound_volume);
    if (fclose(out) != 0) {
        SR_LOG_WARN("config: failed to finish writing %s", tmp_path);
        remove(tmp_path);
        return;
    }
    if (rename(tmp_path, GAME_CONFIG_PATH) != 0) {
        /* Windows does not replace an existing destination with rename(). */
        remove(GAME_CONFIG_PATH);
        if (rename(tmp_path, GAME_CONFIG_PATH) != 0) {
            SR_LOG_WARN("config: failed to replace %s", GAME_CONFIG_PATH);
            remove(tmp_path);
        }
    }
}

/* Headless mode: no window, renderer or audio device, no 60 Hz pacing. Frames
 * still run; screenshots come straight from the PPU framebuffer and --record
 * pipes the same pixels to ffmpeg. Works over RDP without taking over a screen. */
static bool          s_headless    = false;
static const char   *s_record_path = NULL;
static FILE         *s_record_pipe = NULL;
static int           s_rec_w = 0, s_rec_h = 0;

/* Enhanced soundtrack support ---------------------------------------------
 * The game's SPC sound driver starts background music with command 4
 * (parameter low byte = music sequence ID; the high byte selects the loaded
 * sound bank in the original 65816 helper).  When the matching MP3 is found
 * in enhanced/Soundtrack/, the original SPC music sequence keeps running for
 * timing/cutscene sync but its music-owned DSP voices are muted while the MP3
 * streams through the same SDL audio device and is mixed into the game's
 * output.  Sound-effect voices remain live.  Tracks without an enhanced match
 * keep their original SPC music. */
typedef struct EnhancedMusicEntry {
    int bank;   /* 0 = gameplay sound bank, 3 = boot/title/ending bank */
    int track;  /* low byte of the SPC command-4 parameter */
    float gain; /* normalization gain (see ENHANCED_MUSIC_TARGET_LUFS) */
    const char *asset;
} EnhancedMusicEntry;

/* The original SPC tracks average about -25.6 LUFS (EBU R128, measured from
 * the soundtrack SPC captures; range -22.0..-28.8 LUFS).  Each enhanced MP3 is
 * mastered much hotter and more varied (-7.4..-21.0 LUFS), so normalize every
 * track to the same target near the original game's music level.  Gains are
 * 10^((target - raw_MP3_LUFS)/20), calculated from ffmpeg ebur128
 * integrated-loudness measurements. */
#define ENHANCED_MUSIC_TARGET_LUFS (-25.6f)

static const EnhancedMusicEntry s_enhanced_tracks[] = {
    /* bank 0 (gameplay) — matched from the SPC soundtrack set */
    { 0,  1, 0.138038f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[4_-_Tenth_Street].mp3" },
    /* These two are deliberately +20% (+1.58 dB) above the -25.6 LUFS target. */
    { 0,  2, 0.294565f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[9_-_Sleazy_bar].mp3" },
    { 0,  3, 0.194984f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[10_-_Ghouls].mp3" },
    { 0,  4, 0.278612f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[7_-_Seems_familiar...].mp3" },
    { 0,  5, 0.175462f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[3_-_The_Cage].mp3" },
    { 0,  6, 0.237137f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[8_-_Gunfight].mp3" },
    { 0,  7, 0.213796f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[12_-_Morgue].mp3" },
    { 0,  8, 0.363078f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[11_-_The_Matrix].mp3" },
    { 0,  9, 0.254097f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[2_-_Funky_conversation].mp3" },
    { 0, 10, 0.213796f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[1_-_Shady_conversation].mp3" },
    { 0, 11, 0.588844f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[6_-_Dead].mp3" },
    { 0, 12, 0.141254f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[5_-_Uptown].mp3" },
    /* bank 3 (intro / title / ending) */
    { 3,  2, 0.237137f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[13_-_Title_screen].mp3" },
    { 3,  3, 0.123027f, "enhanced/Soundtrack/Shadowrun_(SNES)_music_Revamp_[14_-_Ending].mp3" },
};

static drmp3           s_enh_music;
static bool            s_enh_open = false;
static bool            s_enh_active = false;
static bool            s_enh_sync_pending = true;
static bool            s_enh_internal_cmd = false;
static SDL_AudioStream *s_enh_stream = NULL;
static int             s_enh_channels = 2;
static float           s_enh_gain = 1.0f;
static char            s_enh_path[1024];
static int             s_enh_bank = -1;
static int             s_enh_track = -1;
static int16_t         s_enh_mp3_in[1024 * 2];
static int16_t         s_enh_mp3_out[4096 * 2];

static const EnhancedMusicEntry *enhanced_music_entry(int bank, int track) {
    for (size_t i = 0; i < sizeof(s_enhanced_tracks) / sizeof(s_enhanced_tracks[0]); i++) {
        if (s_enhanced_tracks[i].bank == bank && s_enhanced_tracks[i].track == track)
            return &s_enhanced_tracks[i];
    }
    return NULL;
}

static const char *enhanced_music_asset(int bank, int track) {
    const EnhancedMusicEntry *entry = enhanced_music_entry(bank, track);
    return entry ? entry->asset : NULL;
}

static void enhanced_music_close(void) {
    if (s_enh_stream) {
        SDL_AudioStreamClear(s_enh_stream);
        SDL_FreeAudioStream(s_enh_stream);
        s_enh_stream = NULL;
    }
    if (s_enh_open) {
        drmp3_uninit(&s_enh_music);
        s_enh_open = false;
    }
    s_enh_active = false;
    s_enh_path[0] = '\0';
}

static void enhanced_apply_dsp_mute(bool enabled) {
    if (!enabled || s_headless) enabled = false;
    Snes *sn = snesrecomp_get_snes();
    if (sn && sn->apu && sn->apu->dsp) dsp_set_music_mute(sn->apu->dsp, enabled);
}

static void enhanced_music_stop(void) {
    enhanced_music_close();
    s_enh_bank = -1;
    s_enh_track = -1;
    enhanced_apply_dsp_mute(false);
}

static bool enhanced_music_start(int bank, int track) {
    if (s_enh_active && s_enh_bank == bank && s_enh_track == track) {
        enhanced_apply_dsp_mute(true);
        return true;
    }
    enhanced_music_close();
    s_enh_bank = -1;
    s_enh_track = -1;
    if (!s_enhanced_music || s_headless || bank < 0 || track <= 0) return false;
    const EnhancedMusicEntry *entry = enhanced_music_entry(bank, track);
    if (!entry) return false;
    const char *asset = entry->asset;
    char resolved[sizeof(s_enh_path)];
    if (!platform_asset_path(asset, resolved, sizeof(resolved))) return false;
    if (!drmp3_init_file(&s_enh_music, resolved, NULL)) return false;
    s_enh_open = true;
    s_enh_channels = (int)s_enh_music.channels;
    if (s_enh_channels < 1 || s_enh_channels > 2) {
        enhanced_music_close();
        return false;
    }
    s_enh_stream = SDL_NewAudioStream(
        AUDIO_S16, (Uint8)s_enh_channels, s_enh_music.sampleRate,
        AUDIO_S16, 2, 32040);
    if (!s_enh_stream) {
        enhanced_music_close();
        return false;
    }
    snprintf(s_enh_path, sizeof(s_enh_path), "%s", resolved);
    s_enh_active = true;
    s_enh_bank = bank;
    s_enh_track = track;
    s_enh_gain = entry->gain;
    enhanced_apply_dsp_mute(true);
    SR_LOG_INFO("audio: enhanced soundtrack track %d/%d -> %s",
                bank, track, asset);
    return true;
}

/* Add the active enhanced track to the game's stereo frame buffer. */
static void enhanced_music_mix(int16_t *mix, int frames) {
    if (!s_enh_active || !s_enh_stream || !s_enh_open || frames <= 0) return;
    float music_gain = s_enh_gain *
                       ((float)effective_music_volume() / 100.0f);
    int done = 0;
    int guard = 0;
    while (done < frames && guard < 64) {
        int avail = SDL_AudioStreamAvailable(s_enh_stream);
        if (avail >= 4) {
            int want = (frames - done) * 4;
            if (want > avail) want = avail;
            if (want > (int)sizeof(s_enh_mp3_out)) want = (int)sizeof(s_enh_mp3_out);
            want -= want & 3;
            if (want > 0) {
                int got = SDL_AudioStreamGet(s_enh_stream, s_enh_mp3_out, want);
                if (got > 0) {
                    int gf = got / 4;
                    for (int i = 0; i < gf; i++) {
                        for (int c = 0; c < 2; c++) {
                            int idx = (done + i) * 2 + c;
                            int v = (int)mix[idx] +
                                    (int)((float)s_enh_mp3_out[i * 2 + c] * music_gain);
                            if (v > 32767) v = 32767;
                            else if (v < -32768) v = -32768;
                            mix[idx] = (int16_t)v;
                        }
                    }
                    done += gf;
                }
            }
            if (done >= frames) break;
        }
        drmp3_uint64 gotf = drmp3_read_pcm_frames_s16(
            &s_enh_music, 1024, (drmp3_int16 *)s_enh_mp3_in);
        if (gotf == 0) {
            if (!drmp3_seek_to_pcm_frame(&s_enh_music, 0)) {
                enhanced_music_stop();
                break;
            }
            gotf = drmp3_read_pcm_frames_s16(
                &s_enh_music, 1024, (drmp3_int16 *)s_enh_mp3_in);
            if (gotf == 0) {
                enhanced_music_stop();
                break;
            }
        }
        int bytes = (int)(gotf * (drmp3_uint64)s_enh_channels *
                          sizeof(drmp3_int16));
        if (SDL_AudioStreamPut(s_enh_stream, s_enh_mp3_in, bytes) != 0) {
            enhanced_music_stop();
            break;
        }
        guard++;
    }
}

/* Send one SPC command through the same handshake the game uses. */
static void enhanced_send_spc_cmd(uint8_t cmd, uint16_t param) {
    Snes *sn = snesrecomp_get_snes();
    if (!sn || !sn->apu) return;
    uint8_t seq = (uint8_t)(sn->apu->inPorts[0] + 1);
    s_enh_internal_cmd = true;
    snes_write(sn, 0x002142, (uint8_t)(param & 0xff));
    snes_write(sn, 0x002143, (uint8_t)(param >> 8));
    snes_write(sn, 0x002141, cmd);
    snes_write(sn, 0x002140, seq);
    sn->ram[0x1d00] = seq;
    s_enh_internal_cmd = false;
}

static void enhanced_read_apu_track_ex(Snes *sn, int *bank, int *track,
                                       bool *apu_stopped) {
    *bank = -1;
    *track = 0;
    if (apu_stopped) *apu_stopped = false;
    if (!sn || !sn->apu) return;
    uint16_t table = (uint16_t)(sn->apu->ram[0x1d] |
                                ((uint16_t)sn->apu->ram[0x1e] << 8));
    *bank = (table < 0x8000) ? 3 : 0;
    *track = sn->apu->ram[0x88];
    if (*track == 0) {
        /* A save state captured while an enhanced MP3 was playing has the
         * SPC music stopped, but the game still knows its requested track in
         * WRAM $1cfa.  Use that to resume/restore the right music on load. */
        uint16_t music = (uint16_t)(sn->ram[0x1cfa] |
                                    ((uint16_t)sn->ram[0x1cfb] << 8));
        if (music > 0 && music <= 0xff) {
            *track = (int)music;
            if (apu_stopped) *apu_stopped = true;
        }
    }
}

static void enhanced_read_apu_track(Snes *sn, int *bank, int *track) {
    enhanced_read_apu_track_ex(sn, bank, track, NULL);
}

static void enhanced_sync_from_apu(void) {
    s_enh_sync_pending = false;
    if (s_headless) return;
    Snes *sn = snesrecomp_get_snes();
    int bank = -1, track = 0;
    bool apu_stopped = false;
    enhanced_read_apu_track_ex(sn, &bank, &track, &apu_stopped);
    bool mapped = s_enhanced_music && track > 0 && bank >= 0 &&
                  enhanced_music_asset(bank, track) != NULL;
    if (mapped && enhanced_music_start(bank, track)) {
        if (apu_stopped) {
            /* Older/other save states may have the SPC music stopped (for
             * example states saved by an enhanced-music build that stopped
             * the sequence).  Restart the original track too, but keep its
             * music voices muted: the SPC driver's timing/beat sync must run
             * for cutscenes and the game's main-menu transition. */
            uint16_t param = (bank == 0) ? (uint16_t)(0x0100 | track)
                                         : (uint16_t)track;
            enhanced_send_spc_cmd(0x04, param);
        }
        return;
    }
    enhanced_music_stop();
    if (apu_stopped && track > 0 && bank >= 0) {
        /* Restore the original SPC music when no enhanced match is active
         * (e.g. a save made with enhanced music ON is loaded with it OFF). */
        uint16_t param = (bank == 0) ? (uint16_t)(0x0100 | track)
                                     : (uint16_t)track;
        enhanced_send_spc_cmd(0x04, param);
    }
}

static void apply_enhanced_music_setting(int enabled) {
    enabled = enabled ? 1 : 0;
    if (enabled == s_enhanced_music) return;
    s_enhanced_music = enabled;
    SR_LOG_INFO("audio: enhanced soundtrack %s", enabled ? "ON" : "OFF");
    if (s_headless) {
        enhanced_music_stop();
        return;
    }
    if (!enabled) {
        /* The original SPC track has been running muted (its timing drives
         * the game's cutscene/menu sync).  Stopping the MP3 and clearing the
         * DSP mute mask restores it seamlessly, with no restart. */
        enhanced_music_stop();
    } else {
        Snes *sn = snesrecomp_get_snes();
        int bank = -1, track = 0;
        bool apu_stopped = false;
        enhanced_read_apu_track_ex(sn, &bank, &track, &apu_stopped);
        if (track > 0 && enhanced_music_asset(bank, track) &&
            enhanced_music_start(bank, track)) {
            if (apu_stopped) {
                uint16_t param = (bank == 0) ? (uint16_t)(0x0100 | track)
                                             : (uint16_t)track;
                enhanced_send_spc_cmd(0x04, param);
            }
        } else {
            enhanced_music_stop();
        }
    }
}

/* Called by the native APU-port layer before a command's port-0 handshake is
 * written.  Returning a different parameter rewrites the command; returning
 * the input leaves the game's original SPC playback untouched. */
uint16_t platform_game_music_filter(uint8_t cmd, uint16_t param) {
    /* The previous SPC command's handshake echo has been received by now, so
     * any temporary SFX tweak has been consumed by the SPC driver. */
    enhanced_sfx_tweak_restore();
    if (cmd == 0x05 && (param & 0x00FFu) == ENEMY_DEATH_SFX_ID &&
        effective_enhanced_sound()) {
        extern uint8_t sr_enemy_death_sound_take(void) __attribute__((weak));
        uint8_t profile = sr_enemy_death_sound_take ?
                          sr_enemy_death_sound_take() : 0u;
        if (profile != 0u)
            enemy_death_sound_apply(ENEMY_DEATH_SFX_ID, profile);
    }
    if (cmd == 0x05 && effective_gun_sound() &&
        gun_sound_is_id((int)(param & 0x00FFu))) {
        extern bool sr_gun_sound_take(uint8_t sfx_id, uint8_t *damage_out,
                                      uint16_t *weapon_kind_out) __attribute__((weak));
        uint8_t damage = 0;
        uint16_t weapon_kind = 0;
        if (sr_gun_sound_take &&
            sr_gun_sound_take((uint8_t)(param & 0x00FFu), &damage, &weapon_kind))
            gun_sound_apply((int)(param & 0x00FFu), weapon_kind, damage);
    }
    if (cmd != 0x04 || s_enh_internal_cmd || s_headless) return param;
    if (param == 0) {
        enhanced_music_stop();
        return 0;
    }
    int track = (int)(param & 0xff);
    if (track <= 0 || !s_enhanced_music) {
        enhanced_music_stop();
        return param;
    }
    Snes *sn = snesrecomp_get_snes();
    int bank = -1, ignored = 0;
    enhanced_read_apu_track(sn, &bank, &ignored);
    /* When the game itself starts the next track after a stop command, the
     * APU $88 byte may be zero; the bank is still the one held by $1D/$1E. */
    if (bank < 0 || !enhanced_music_asset(bank, track)) {
        enhanced_music_stop();
        return param;
    }
    if (!enhanced_music_start(bank, track)) {
        enhanced_music_stop();
        return param;
    }
    /* Keep the original SPC command untouched so the sound driver keeps its
     * music sequence/beat timing alive for the game's cutscene sync.  The
     * DSP mute mask silences only the music-owned voices while the MP3 is
     * mixed; unowned voices (sound effects) remain audible. */
    return param;
}

void platform_game_music_sync_reset(void) {
    enhanced_music_stop();
    enhanced_sound_reset_filter();
    s_enh_sync_pending = true;
}

/* (Re)create the streaming game texture with the given filter (0=nearest,
 * 1=linear). Called at init and when the menu changes the filter. */
static void recreate_texture(int filter) {
    int fbw = snesrecomp_framebuffer_width();
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, filter ? "1" : "0");
    if (s_texture) SDL_DestroyTexture(s_texture);
    s_texture = SDL_CreateTexture(s_renderer,
        SDL_PIXELFORMAT_RGBX8888, SDL_TEXTUREACCESS_STREAMING,
        fbw, SNES_RENDER_HEIGHT);
    s_cur_filter = filter;
    if (s_texture && s_have_last_frame)
        SDL_UpdateTexture(s_texture, NULL, s_last_frame, fbw * 4);
}

/* Screenshot state */
static int  s_screenshot_counter = 0;
static bool s_screenshot_requested = false;

/* Toast notification state */
static char         s_toast_msg[256] = {0};
static Uint32       s_toast_start = 0;
static SDL_Texture *s_toast_tex = NULL;
static int          s_toast_w = 0;
static int          s_toast_h = 0;
#define TOAST_DURATION_MS  2500
#define TOAST_FADE_MS       500
#define TOAST_PADDING       8

#ifdef SNESRECOMP_HAS_TTF
static TTF_Font *s_font = NULL;
#endif

/* NTSC frame time: ~16.6393 ms (60.098 Hz) */
static const double FRAME_TIME_MS = 1000.0 / 60.098;

static void show_toast(const char *msg) {
    snprintf(s_toast_msg, sizeof(s_toast_msg), "%s", msg);
    s_toast_start = SDL_GetTicks();

    /* Destroy previous toast texture */
    if (s_toast_tex) {
        SDL_DestroyTexture(s_toast_tex);
        s_toast_tex = NULL;
    }

#ifdef SNESRECOMP_HAS_TTF
    if (s_font && s_renderer) {
        SDL_Color white = {255, 255, 255, 255};
        SDL_Surface *surf = TTF_RenderText_Blended(s_font, msg, white);
        if (surf) {
            s_toast_tex = SDL_CreateTextureFromSurface(s_renderer, surf);
            s_toast_w = surf->w;
            s_toast_h = surf->h;
            SDL_FreeSurface(surf);
            SDL_SetTextureBlendMode(s_toast_tex, SDL_BLENDMODE_BLEND);
        }
    }
#endif
}

/* Quick save/load confirmation drawn in the bottom-left with the built-in
 * bitmap font, so it works with or without TTF. Independent of the
 * screenshot toast (which remains bottom-right). */
static char   s_quick_osd_msg[64] = {0};
static Uint32 s_quick_osd_start = 0;
#define QUICK_OSD_DURATION_MS 2500
#define QUICK_OSD_FADE_MS      500

static void show_quick_osd(const char *msg) {
    snprintf(s_quick_osd_msg, sizeof(s_quick_osd_msg), "%s", msg);
    s_quick_osd_start = SDL_GetTicks();
}

static int clamp_speed(int speed) {
    if (speed < 1) return 1;
    if (speed > 3) return 3;
    return speed;
}

static void reset_fps_window(void) {
    s_fps_window_start = 0;
    s_fps_frames = 0;
}

static void fps_tick(void) {
    uint64_t now = SDL_GetPerformanceCounter();
    if (!s_fps_window_start) {
        s_fps_window_start = now;
        s_fps_frames = 1;
        return;
    }
    s_fps_frames++;
    uint64_t freq = SDL_GetPerformanceFrequency();
    if (!freq) return;
    uint64_t elapsed = now - s_fps_window_start;
    if (elapsed * 2 >= freq) { /* update twice per second */
        double secs = (double)elapsed / (double)freq;
        int fps = (int)((double)s_fps_frames / secs + 0.5);
        if (fps < 0) fps = 0;
        s_fps_value = fps;
        s_fps_window_start = now;
        s_fps_frames = 0;
    }
}

static void set_speed_runtime(int speed) {
    speed = clamp_speed(speed);
    if (speed == s_speed) return;
    s_speed = speed;
    s_present_phase = 0;
    reset_fps_window();
    if (s_audio_dev > 0) SDL_ClearQueuedAudio(s_audio_dev);
    s_frame_start = SDL_GetPerformanceCounter();
    SR_LOG_INFO("speed: %dX", s_speed);
}

int platform_get_speed(void) {
    return s_speed;
}

void platform_set_speed(int speed) {
    int v = clamp_speed(speed);
    if (v == s_speed) return;
    set_speed_runtime(v);
    /* The persistent bottom-right speed badge provides the visual feedback;
     * no toast is needed here. */
}

void platform_reset_speed(void) {
    if (s_speed != 1) set_speed_runtime(1);
    s_present_phase = 0;
    reset_fps_window();
}

bool platform_mouse_input_enabled(void) {
    return s_mouse_aim != 0;
}

bool platform_assault_auto_fire_enabled(void) {
    return s_assault_auto != 0;
}


static void take_screenshot(void) {
    int w, h;
    SDL_GetRendererOutputSize(s_renderer, &w, &h);

    uint8_t *pixels = (uint8_t *)malloc(w * h * 4);
    if (!pixels) return;

    if (SDL_RenderReadPixels(s_renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                             pixels, w * 4) == 0) {
        char filename[512];
        snprintf(filename, sizeof(filename), "screenshot_%04d.png",
                 s_screenshot_counter++);
        stbi_write_png(filename, w, h, 4, pixels, w * 4);
        printf("Screenshot saved: %s\n", filename);
        fflush(stdout);
        show_toast(filename);
    }
    free(pixels);
}

static void draw_toast(void) {
    if (s_toast_msg[0] == '\0') return;

    Uint32 elapsed = SDL_GetTicks() - s_toast_start;
    if (elapsed >= TOAST_DURATION_MS) {
        s_toast_msg[0] = '\0';
        if (s_toast_tex) {
            SDL_DestroyTexture(s_toast_tex);
            s_toast_tex = NULL;
        }
        return;
    }

    /* Compute alpha (fade out in last TOAST_FADE_MS) */
    float alpha = 1.0f;
    if (elapsed > TOAST_DURATION_MS - TOAST_FADE_MS) {
        alpha = (float)(TOAST_DURATION_MS - elapsed) / (float)TOAST_FADE_MS;
    }

    int win_w, win_h;
    SDL_GetRendererOutputSize(s_renderer, &win_w, &win_h);

    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_BLEND);

    if (s_toast_tex) {
        /* Draw background box */
        int box_w = s_toast_w + TOAST_PADDING * 2;
        int box_h = s_toast_h + TOAST_PADDING * 2;
        int box_x = win_w - box_w - TOAST_PADDING;
        int box_y = win_h - box_h - TOAST_PADDING;

        SDL_Rect bg = { box_x, box_y, box_w, box_h };
        SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, (Uint8)(180 * alpha));
        SDL_RenderFillRect(s_renderer, &bg);

        /* Draw text */
        SDL_Rect dst = { box_x + TOAST_PADDING, box_y + TOAST_PADDING,
                         s_toast_w, s_toast_h };
        SDL_SetTextureAlphaMod(s_toast_tex, (Uint8)(255 * alpha));
        SDL_RenderCopy(s_renderer, s_toast_tex, NULL, &dst);
    } else {
        /* Fallback: no TTF — draw a simple bar */
        int bar_h = 20;
        SDL_Rect bar = { 0, win_h - bar_h, win_w, bar_h };
        SDL_SetRenderDrawColor(s_renderer, 40, 40, 40, (Uint8)(200 * alpha));
        SDL_RenderFillRect(s_renderer, &bar);
    }
}

void platform_set_headless(const char *record_path) {
    s_headless = true;
    s_record_path = record_path;
}

bool platform_is_headless(void) { return s_headless; }

/* Active picture (overscan cropped) from the PPU buffer: bytes are X,B,G,R. */
static void headless_capture(const uint8_t *fb) {
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int fbw = snesrecomp_framebuffer_width();
    const uint8_t *src = fb + (size_t)ry * fbw * 4 + rx * 4;

    if (s_screenshot_requested) {
        s_screenshot_requested = false;
        uint8_t *rgba = (uint8_t *)malloc((size_t)rw * rh * 4);
        if (rgba) {
            for (int y = 0; y < rh; y++)
                for (int x = 0; x < rw; x++) {
                    const uint8_t *p = src + ((size_t)y * fbw + x) * 4;
                    uint8_t *q = rgba + ((size_t)y * rw + x) * 4;
                    q[0] = p[3]; q[1] = p[2]; q[2] = p[1]; q[3] = 255;
                }
            char filename[64];
            snprintf(filename, sizeof(filename), "screenshot_%04d.png", s_screenshot_counter++);
            stbi_write_png(filename, rw, rh, 4, rgba, rw * 4);
            printf("Screenshot saved: %s\n", filename);
            fflush(stdout);
            free(rgba);
        }
    }

    if (!s_record_path) return;
    if (!s_record_pipe) {
        /* ponytail: frame size fixed by the first frame; a later overscan switch
         * is cropped/padded to it rather than restarting the encoder. */
        s_rec_w = rw; s_rec_h = rh;
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
            "ffmpeg -y -loglevel error -f rawvideo -pix_fmt abgr -s %dx%d -r 60.098 -i - "
            "-c:v libx264 -pix_fmt yuv420p \"%s\"", s_rec_w, s_rec_h, s_record_path);
#ifdef _WIN32
        s_record_pipe = _popen(cmd, "wb");
#else
        s_record_pipe = popen(cmd, "w");
#endif
        if (!s_record_pipe) {
            SR_LOG_ERROR("platform: could not start ffmpeg for --record (is it on PATH?)");
            s_record_path = NULL;
            return;
        }
    }
    static uint8_t blank[SNES_RENDER_MAX_WIDTH * 4];
    for (int y = 0; y < s_rec_h; y++)
        fwrite(y < rh ? src + (size_t)y * fbw * 4 : blank, 1, (size_t)s_rec_w * 4, s_record_pipe);
}

static int current_render_width(void) {
    return snesrecomp_framebuffer_width();
}

static void apply_window_mode(SDL_Window *win, int mode, int scale) {
    if (!win) return;
    if (mode == SNES_DISPLAY_WINDOWED) {
        SDL_SetWindowFullscreen(win, 0);
        SDL_SetWindowBordered(win, SDL_TRUE);
        SDL_SetWindowSize(win, current_render_width() * scale / 2,
                                SNES_RENDER_HEIGHT * scale / 2);
        SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    } else if (mode == SNES_DISPLAY_FULLSCREEN) {
        SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN);
    } else {
        SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);
    }
}

/* SNES active pixels have an 8:7 pixel aspect (256x224 -> ~292x224 display),
 * while a 4:3 CRT/TV presentation is also selectable. In either corrected mode
 * fit the picture into the available area, letterboxing or pillarboxing the
 * remainder; STRETCH fills the area without correction. */
#define SNES_PIXEL_ASPECT_NUM 8
#define SNES_PIXEL_ASPECT_DEN 7

static SDL_Rect game_destination_rect(int out_w, int out_h, int menu_h) {
    SDL_Rect dst = { 0, menu_h, out_w, out_h - menu_h };
    if (out_w <= 0 || dst.h <= 0) return dst;
    if (s_aspect_mode == SNES_ASPECT_STRETCH) return dst;

    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int snes_w = rw / 2, snes_h = rh / 2;
    if (snes_w <= 0 || snes_h <= 0) {
        snes_w = 256;
        snes_h = 224;
    }

    double aspect;
    if (s_aspect_mode == SNES_ASPECT_4_3) {
        aspect = 4.0 / 3.0;
    } else {
        aspect = ((double)snes_w * (double)SNES_PIXEL_ASPECT_NUM) /
                 ((double)snes_h * (double)SNES_PIXEL_ASPECT_DEN);
    }

    if (s_integer_scale) {
        /* Integer scale the aspect-corrected picture. Like RetroArch's
         * Integer Scale, this keeps the requested aspect geometry and uses
         * the largest whole factor that fits, centering the remainder as
         * black borders. STRETCH scales the raw frame dimensions. */
        int content_w, content_h;
        if (s_aspect_mode == SNES_ASPECT_STRETCH) {
            content_w = snes_w;
            content_h = snes_h;
        } else {
            content_h = snes_h;
            content_w = (int)((double)content_h * aspect + 0.5);
        }
        if (content_w > 0 && content_h > 0 &&
            content_w <= dst.w && content_h <= dst.h) {
            int sx = dst.w / content_w;
            int sy = dst.h / content_h;
            int scale = sx < sy ? sx : sy;
            if (scale >= 1) {
                int w = content_w * scale;
                int h = content_h * scale;
                dst.x = (out_w - w) / 2;
                dst.y = menu_h + (dst.h - h) / 2;
                dst.w = w;
                dst.h = h;
                return dst;
            }
        }
        /* No room for a whole 1x picture: fall back to normal fitting. */
    }

    const double avail = (double)out_w / (double)dst.h;
    if (avail > aspect) {
        int w = (int)((double)dst.h * aspect + 0.5);
        if (w < 1) w = 1;
        dst.x = (out_w - w) / 2;
        dst.w = w;
    } else {
        int h = (int)((double)out_w / aspect + 0.5);
        if (h < 1) h = 1;
        dst.y = menu_h + (dst.h - h) / 2;
        dst.h = h;
    }
    return dst;
}

/* Field camera scroll in logical pixels.  WRAM $0CE0/$0CE2 are quarter-pixel
 * scroll values; the rain shader uses this to stay anchored in the world
 * instead of moving with the screen. */
static void rain_world_scroll(float *sx, float *sy) {
    *sx = 0.0f;
    *sy = 0.0f;
    Snes *sn = snesrecomp_get_snes();
    if (!sn) return;
    int wx = (int)sn->ram[0x0ce0] | ((int)sn->ram[0x0ce1] << 8);
    int wy = (int)sn->ram[0x0ce2] | ((int)sn->ram[0x0ce3] << 8);
    *sx = (float)(wx >> 2);
    *sy = (float)(wy >> 2);
}

/* Draw the current texture's active picture into the window, optionally below
 * the ImGui menu bar, with black (or menu-bar-coloured) borders. */
static void render_game_scene(int menu_h) {
    if (!s_renderer || !s_texture) return;

    /* Crop the PPU's black overscan bands (the active picture is centred in the
     * 478-tall buffer), and place the game below the menu bar so the menu never
     * covers the top-of-screen HUD (lap timer/position). */
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    SDL_Rect src = { rx, ry, rw, rh };
    int out_w = 0, out_h = 0;
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    SDL_Rect dst = game_destination_rect(out_w, out_h, menu_h);

    /* Clear to the menu-bar colour so the strip above the game (which the ImGui
     * menu bar doesn't fully paint) blends with the menu instead of showing
     * black. Falls back to black when the menu is disabled. */
    int br = 0, bg = 0, bb = 0;
    if (menu_h > 0) menu_overlay_get_bar_color(&br, &bg, &bb);
    SDL_SetRenderDrawColor(s_renderer, (Uint8)br, (Uint8)bg, (Uint8)bb, 255);
    SDL_RenderClear(s_renderer);
    if (s_have_last_frame && shader_gl_active()) {
        SDL_RenderFlush(s_renderer);
        int fbw = snesrecomp_framebuffer_width();
        float scroll_x = 0.0f, scroll_y = 0.0f;
        rain_world_scroll(&scroll_x, &scroll_y);
        if (shader_gl_render(s_last_frame, fbw, rx, ry, rw, rh, &dst,
                             scroll_x, scroll_y))
            return;
    }
    SDL_RenderCopy(s_renderer, s_texture, &src, &dst);
}

/* Small bitmap-text + speed badge helpers for the in-game overlay. */
static void draw_badge_text(const char *text, int x, int y, int scale,
                            SDL_Color color) {
    SDL_SetRenderDrawColor(s_renderer, color.r, color.g, color.b, color.a);
    int pen = x;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char ch = *p;
        if (ch >= 'a' && ch <= 'z') ch = (unsigned char)(ch - 32);
        if (ch < 32 || ch > 126) ch = ' ';
        const unsigned char *cols = launcher_font5x7[ch - 32];
        for (int row = 0; row < 7; row++) {
            for (int col = 0; col < 5; col++) {
                if ((cols[col] >> row) & 1) {
                    SDL_Rect r = { pen + col * scale, y + row * scale,
                                   scale, scale };
                    SDL_RenderFillRect(s_renderer, &r);
                }
            }
        }
        pen += 6 * scale;
    }
}

static int draw_overlay_badge(const char *label, int right_x, int bottom_y,
                              int scale, SDL_Color border) {
    int text_w = (int)strlen(label) * 6 * scale - scale;
    int text_h = 7 * scale;
    int pad_x = 6 * scale, pad_y = 4 * scale;
    int badge_w = text_w + pad_x * 2;
    int badge_h = text_h + pad_y * 2;
    int bx = right_x - badge_w;
    int by = bottom_y - badge_h;
    if (bx < 0) bx = 0;
    if (by < 0) by = 0;
    SDL_Color fg = { 245, 250, 255, 255 };

    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_BLEND);
    SDL_Rect bg = { bx, by, badge_w, badge_h };
    SDL_SetRenderDrawColor(s_renderer, 6, 12, 20, 175);
    SDL_RenderFillRect(s_renderer, &bg);

    int bt = (scale > 1) ? 2 : 1;
    SDL_SetRenderDrawColor(s_renderer, border.r, border.g, border.b, border.a);
    SDL_Rect top = { bx, by, badge_w, bt };
    SDL_Rect bot = { bx, by + badge_h - bt, badge_w, bt };
    SDL_Rect left = { bx, by, bt, badge_h };
    SDL_Rect right = { bx + badge_w - bt, by, bt, badge_h };
    SDL_RenderFillRect(s_renderer, &top);
    SDL_RenderFillRect(s_renderer, &bot);
    SDL_RenderFillRect(s_renderer, &left);
    SDL_RenderFillRect(s_renderer, &right);

    draw_badge_text(label, bx + pad_x, by + pad_y, scale, fg);
    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_NONE);
    return badge_h;
}

/* Bottom-right status badges, anchored to the full output window rather than
 * the aspect-corrected gameplay picture. The speed badge is shown only while
 * fast-forwarding (2X/3X); FPS sits directly above it when both are present,
 * or in the bottom-right corner when running at normal 1X speed. */
static void draw_status_indicators(void) {
    if (!s_renderer) return;
    int out_w = 0, out_h = 0;
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    if (out_w <= 0 || out_h <= 0) return;

    int scale = (out_h >= 300) ? 2 : 1;
    int margin = 8 * scale;
    int gap = 4 * scale;
    int right_x = out_w - margin;
    int bottom_y = out_h - margin;

    int speed_h = 0;
    if (s_speed > 1) {
        char speed_label[24];
        snprintf(speed_label, sizeof(speed_label), "SPEED %dX", s_speed);
        SDL_Color speed_border = { 255, 190, 90, 230 };
        speed_h = draw_overlay_badge(speed_label, right_x, bottom_y,
                                     scale, speed_border);
    }

    if (s_show_fps) {
        char fps_label[24];
        snprintf(fps_label, sizeof(fps_label), "FPS %d", s_fps_value);
        SDL_Color fps_border = { 130, 220, 170, 200 };
        int fps_bottom = (speed_h > 0) ? bottom_y - speed_h - gap : bottom_y;
        draw_overlay_badge(fps_label, right_x, fps_bottom, scale, fps_border);
    }
}

/* Bottom-left quick save/load message (fades out after a couple seconds). */
static void draw_quick_osd(void) {
    if (!s_renderer || s_quick_osd_msg[0] == '\0') return;
    Uint32 elapsed = SDL_GetTicks() - s_quick_osd_start;
    if (elapsed >= QUICK_OSD_DURATION_MS) {
        s_quick_osd_msg[0] = '\0';
        return;
    }
    float alpha = 1.0f;
    if (elapsed > QUICK_OSD_DURATION_MS - QUICK_OSD_FADE_MS) {
        alpha = (float)(QUICK_OSD_DURATION_MS - elapsed) /
                (float)QUICK_OSD_FADE_MS;
    }
    int out_w = 0, out_h = 0;
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    if (out_w <= 0 || out_h <= 0) return;

    int scale = (out_h >= 300) ? 2 : 1;
    int margin = 8 * scale;
    int pad_x = 6 * scale, pad_y = 4 * scale;
    int text_w = (int)strlen(s_quick_osd_msg) * 6 * scale - scale;
    int text_h = 7 * scale;
    int badge_w = text_w + pad_x * 2;
    int badge_h = text_h + pad_y * 2;
    int bx = margin;
    int by = out_h - margin - badge_h;
    if (by < 0) by = 0;

    SDL_Color fg = { 245, 250, 255, (Uint8)(255 * alpha) };
    SDL_Color border = { 99, 226, 255, (Uint8)(220 * alpha) };
    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_BLEND);
    SDL_Rect bg = { bx, by, badge_w, badge_h };
    SDL_SetRenderDrawColor(s_renderer, 6, 12, 20, (Uint8)(190 * alpha));
    SDL_RenderFillRect(s_renderer, &bg);
    int bt = (scale > 1) ? 2 : 1;
    SDL_SetRenderDrawColor(s_renderer, border.r, border.g, border.b, border.a);
    SDL_Rect top = { bx, by, badge_w, bt };
    SDL_Rect bot = { bx, by + badge_h - bt, badge_w, bt };
    SDL_Rect left = { bx, by, bt, badge_h };
    SDL_Rect right = { bx + badge_w - bt, by, bt, badge_h };
    SDL_RenderFillRect(s_renderer, &top);
    SDL_RenderFillRect(s_renderer, &bot);
    SDL_RenderFillRect(s_renderer, &left);
    SDL_RenderFillRect(s_renderer, &right);
    draw_badge_text(s_quick_osd_msg, bx + pad_x, by + pad_y, scale, fg);
    SDL_SetRenderDrawBlendMode(s_renderer, SDL_BLENDMODE_NONE);
}

/* Apply the launcher's current graphics options immediately. Used by the
 * in-game pause overlay callback and again when the menu closes. */
static void apply_shader_choice(const char *shader) {
    char norm[PLATFORM_SHADER_NAME_MAX] = "";
    if (shader && *shader && strcasecmp(shader, "none") != 0) {
        snprintf(norm, sizeof(norm), "%.*s",
                 (int)strcspn(shader, " \t\r\n"), shader);
    }
    /* Cheap repeat check for the last explicitly requested name. */
    static char requested[PLATFORM_SHADER_NAME_MAX] = "";
    static bool requested_valid = false;
    if (requested_valid && !strcasecmp(requested, norm)) return;
    snprintf(requested, sizeof(requested), "%s", norm);
    requested_valid = true;
    s_shader_error[0] = '\0';
    if (!norm[0]) {
        shader_gl_clear();
        s_shader_name[0] = '\0';
        return;
    }
    if (!shader_gl_available()) {
        snprintf(s_shader_error, sizeof(s_shader_error), "OPENGL SHADER SUPPORT UNAVAILABLE");
        snprintf(s_shader_name, sizeof(s_shader_name), "%s", norm);
        SR_LOG_WARN("shader: '%s' requested but OpenGL renderer is unavailable", norm);
        return;
    }
    char path[PATH_MAX];
    if (!platform_shader_path(norm, path, sizeof(path))) {
        snprintf(s_shader_error, sizeof(s_shader_error), "SHADER FILE NOT FOUND: %s", norm);
        snprintf(s_shader_name, sizeof(s_shader_name), "%s", norm);
        shader_gl_clear();
        SR_LOG_WARN("shader: file not found in shaders/: %s", norm);
        return;
    }
    char err[200] = "";
    if (!shader_gl_load(path, err, sizeof(err))) {
        snprintf(s_shader_error, sizeof(s_shader_error), "SHADER COMPILE FAILED: %s", norm);
        snprintf(s_shader_name, sizeof(s_shader_name), "%s", norm);
        SR_LOG_WARN("shader: failed to load %s: %s", path, err[0] ? err : "unknown error");
        return;
    }
    snprintf(s_shader_name, sizeof(s_shader_name), "%s", norm);
}

static bool shader_name_equal(const char *a, const char *b) {
    if (a && !strcasecmp(a, "none")) a = "";
    if (b && !strcasecmp(b, "none")) b = "";
    if (!a) a = "";
    if (!b) b = "";
    return !strcasecmp(a, b);
}

static void apply_live_graphics(int scale, int filter, int display_mode,
                                int aspect_mode, int integer_scale,
                                int wide_view, const char *shader, int hdr,
                                int weather, int sharpen, int sharpen_level,
                                bool save_config) {
    if (scale < 1) scale = 1;
    if (scale > 6) scale = 6;
    if (display_mode < SNES_DISPLAY_BORDERLESS ||
        display_mode > SNES_DISPLAY_WINDOWED)
        display_mode = SNES_DISPLAY_BORDERLESS;
    if (aspect_mode < SNES_ASPECT_8_7 || aspect_mode > SNES_ASPECT_STRETCH)
        aspect_mode = SNES_ASPECT_8_7;
    int integer = integer_scale ? 1 : 0;
    int wide = wide_view ? 1 : 0;
    int hdr_on = hdr ? 1 : 0;
    int weather_on = weather ? 1 : 0;
    int sharpen_on = sharpen ? 1 : 0;
    if (sharpen_level < 0) sharpen_level = 0;
    if (sharpen_level > 100) sharpen_level = 100;

    bool old_wide = s_wide_view != 0;
    bool shader_changed = shader && !shader_name_equal(shader, s_shader_name);
    bool cfg_changed = scale != s_cur_scale || filter != s_cur_filter ||
                       display_mode != s_display_mode ||
                       aspect_mode != s_aspect_mode ||
                       integer != s_integer_scale ||
                       wide != old_wide ||
                       hdr_on != s_hdr || weather_on != s_weather ||
                       shader_changed ||
                       sharpen_on != s_sharpen ||
                       sharpen_level != s_sharpen_level;
    if (shader_changed) apply_shader_choice(shader);
    shader_gl_set_filter(filter != 0);
    shader_gl_set_hdr(hdr_on != 0);
    shader_gl_set_weather(weather_on != 0);
    shader_gl_set_sharpen(sharpen_on != 0, sharpen_level);
    s_hdr = hdr_on;
    s_weather = weather_on;
    s_sharpen = sharpen_on;
    s_sharpen_level = sharpen_level;

    /* Detect against the actual hardware state as well as our cached mirror:
     * launcher callbacks can update one before the other on the first Start. */
    bool width_changed = snesrecomp_wide_view_enabled() != (wide != 0) ||
                         wide != old_wide;
    if (snesrecomp_wide_view_enabled() != (wide != 0)) {
        snesrecomp_set_wide_view(wide != 0);
        s_have_last_frame = false;
    }
    s_wide_view = wide;
    if (filter != s_cur_filter || width_changed) recreate_texture(filter);

    bool mode_changed = display_mode != s_display_mode;
    bool scale_changed = scale != s_cur_scale;
    s_display_mode = display_mode;
    s_cur_scale = scale;
    s_aspect_mode = aspect_mode;
    s_integer_scale = integer;
    menu_overlay_set_graphics_settings(scale, filter, display_mode,
                                       aspect_mode);

    if (mode_changed ||
        (display_mode == SNES_DISPLAY_WINDOWED && (scale_changed || width_changed))) {
        apply_window_mode(s_window, display_mode, scale);
    }
    if (cfg_changed) {
        SR_LOG_INFO("display: mode=%d scale=%d aspect=%d integer=%d filter=%d wide=%d hdr=%d weather=%d sharpen=%d%%",
                    display_mode, scale, aspect_mode, integer, filter, wide,
                    hdr_on, weather_on, sharpen_on ? sharpen_level : 0);
        if (save_config) config_save_graphics();
    }
}

/* Called every frame while the pause/settings menu is open: apply settings
 * live and redraw the paused game frame beneath the translucent menu. */
static void pause_live_update(void *user, int scale, int filter,
                              int display_mode, int aspect_mode,
                              int integer_scale, int wide_view,
                              const char *shader, int hdr, int weather,
                              int sharpen, int sharpen_level,
                              int enhanced_music, int enhanced_sound,
                              int music_volume, int sound_volume) {
    (void)user;
    apply_audio_volume_settings(music_volume, sound_volume);
    apply_enhanced_sound_setting(enhanced_sound);
    apply_live_graphics(scale, filter, display_mode, aspect_mode, integer_scale,
                        wide_view, shader, hdr, weather, sharpen,
                        sharpen_level, false);
    apply_enhanced_music_setting(enhanced_music);
    render_game_scene(0);
}

/* Startup launcher has no paused game scene to redraw, but updating the
 * Music/Sound sliders should still retune the streaming launcher theme live. */
static void startup_volume_live_update(void *user, int scale, int filter,
                                       int display_mode, int aspect_mode,
                                       int integer_scale, int wide_view,
                                       const char *shader, int hdr, int weather,
                                       int sharpen, int sharpen_level,
                                       int enhanced_music, int enhanced_sound,
                                       int music_volume, int sound_volume) {
    (void)user; (void)scale; (void)filter; (void)display_mode;
    (void)aspect_mode; (void)integer_scale; (void)wide_view; (void)shader;
    (void)hdr; (void)weather; (void)sharpen; (void)sharpen_level;
    (void)enhanced_music;
    apply_audio_volume_settings(music_volume, sound_volume);
    apply_enhanced_sound_setting(enhanced_sound);
}

bool platform_init(const char *window_title, int scale) {
    if (scale < 1) scale = 1;
    if (scale > 8) scale = 8;
    s_launcher_scale = 3;
    s_speed = 1;
    s_present_phase = 0;
    s_show_fps = 0;
    s_mouse_aim = 1;
    s_wide_view = 1;
    s_assault_auto = 1;
    s_integer_scale = 1;
    s_hdr = 0;
    s_weather = 0;
    s_sharpen = 0;
    s_sharpen_level = 30;
    s_shader_name[0] = '\0';
    s_enhanced_music = 1;
    s_enhanced_sound = 1;
    s_music_volume = 100;
    s_sound_volume = 100;
    s_enh_sync_pending = true;
    enhanced_sound_reset_filter();
    s_enh_sound_filter_on = false;
    enhanced_music_stop();
    s_cur_scale = scale;
    s_cur_filter = 0;
    s_display_mode = SNES_DISPLAY_BORDERLESS;
    s_aspect_mode = SNES_ASPECT_STRETCH;
    s_fps_value = 60;
    reset_fps_window();
    s_launcher_loaded_slot = false;
    config_load_graphics();
    apply_audio_volume_settings(s_music_volume, s_sound_volume);
    apply_enhanced_sound_setting(s_enhanced_sound);
    /* Headless/scripted verification stays native-width by default even if the
     * user's saved config enables Wide View; set SMK_WIDE_VIEW=1 to test wide
     * output headlessly. */
    if (platform_is_headless() && !getenv("SMK_WIDE_VIEW"))
        s_wide_view = 0;
    snesrecomp_set_wide_view(s_wide_view != 0);

    int win_w = current_render_width() * scale / 2;
    int win_h = SNES_RENDER_HEIGHT * scale / 2;

    if (s_headless) {
        if (SDL_Init(SDL_INIT_TIMER | SDL_INIT_EVENTS) != 0) {
            SR_LOG_ERROR("SDL_Init failed (headless): %s", SDL_GetError());
            return false;
        }
        menu_overlay_init(NULL, NULL);   /* disables the menu */
        printf("platform: headless%s%s\n",s_record_path ? ", recording to " : "",
               s_record_path ? s_record_path : "");
        return true;
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
        SR_LOG_ERROR("SDL_Init failed: %s", SDL_GetError());
        return false;
    }
    {
        SDL_version ver;
        SDL_GetVersion(&ver);
        SR_LOG_INFO("platform: SDL %u.%u.%u initialized",
                    ver.major, ver.minor, ver.patch);
    }

#ifdef SNESRECOMP_HAS_TTF
    if (TTF_Init() == 0) {
        /* Try common Windows system font paths */
        const char *font_paths[] = {
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
            "C:/Windows/Fonts/consola.ttf",
            NULL
        };
        for (int i = 0; font_paths[i] && !s_font; i++) {
            s_font = TTF_OpenFont(font_paths[i], 14);
        }
    }
#endif

    /* Always create a normal window first. The launcher is shown windowed;
     * the selected game display mode is applied when gameplay starts. */
#ifdef SDL_HINT_IME_SHOW_UI
    /* The port never accepts composed text; keep the Linux IME/character
     * chooser from popping up when a movement key (WASD etc.) is held. */
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "0");
#endif
    uint32_t window_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE;
    s_window = SDL_CreateWindow(
        window_title ? window_title : "snesrecomp",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        win_w, win_h,
        window_flags
    );
    if (!s_window) {
        SR_LOG_ERROR("SDL_CreateWindow failed: %s", SDL_GetError());
        SDL_Quit();
        return false;
    }
    /* Use the packaged Shadowrun icon for the taskbar/window when available. */
    {
        char icon_path[1024];
        if (platform_asset_path("enhanced/Shadowrun Icon.png", icon_path,
                                sizeof(icon_path))) {
            int iw = 0, ih = 0, ich = 0;
            unsigned char *pixels = stbi_load(icon_path, &iw, &ih, &ich, 4);
            if (pixels) {
                SDL_Surface *icon = SDL_CreateRGBSurfaceWithFormatFrom(
                    pixels, iw, ih, 32, iw * 4, SDL_PIXELFORMAT_RGBA32);
                if (icon) {
                    SDL_SetWindowIcon(s_window, icon);
                    SDL_FreeSurface(icon);
                }
                stbi_image_free(pixels);
            }
        }
    }
    SDL_StopTextInput();

    /* Prefer SDL's OpenGL renderer so the optional GLSL shader path is
     * available; fall back to the platform default renderer if OpenGL context
     * creation fails (shaders then report unavailable in Options). */
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "opengl");
    s_renderer = SDL_CreateRenderer(s_window, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!s_renderer) {
        SDL_ResetHint(SDL_HINT_RENDER_DRIVER);
        s_renderer = SDL_CreateRenderer(s_window, -1,
            SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    }
    if (!s_renderer) {
        SR_LOG_ERROR("SDL_CreateRenderer failed: %s", SDL_GetError());
        SDL_DestroyWindow(s_window);
        SDL_Quit();
        return false;
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "1");

    s_texture = SDL_CreateTexture(s_renderer,
        SDL_PIXELFORMAT_RGBX8888,
        SDL_TEXTUREACCESS_STREAMING,
        current_render_width(), SNES_RENDER_HEIGHT);
    if (!s_texture) {
        SR_LOG_ERROR("SDL_CreateTexture failed: %s", SDL_GetError());
        SDL_DestroyRenderer(s_renderer);
        SDL_DestroyWindow(s_window);
        SDL_Quit();
        return false;
    }

    /* Initialize audio */
    SDL_AudioSpec want, have;
    SDL_memset(&want, 0, sizeof(want));
    want.freq = 32040;
    want.format = AUDIO_S16;
    want.channels = 2;
    want.samples = 512;
    want.callback = NULL;

    s_audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (s_audio_dev > 0) {
        SDL_PauseAudioDevice(s_audio_dev, 0);
    }

    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);
    SDL_RenderClear(s_renderer);
    SDL_RenderPresent(s_renderer);

    /* ImGui menu overlay (no-op in headless/scripted runs). */
    menu_overlay_init(s_window, s_renderer);
    SDL_StopTextInput();
    shader_gl_init(s_window, s_renderer);
    shader_gl_set_filter(s_cur_filter != 0);
    shader_gl_set_hdr(s_hdr != 0);
    shader_gl_set_weather(s_weather != 0);
    shader_gl_set_sharpen(s_sharpen != 0, s_sharpen_level);
    if (s_shader_name[0]) apply_shader_choice(s_shader_name);
    menu_overlay_set_graphics_settings(s_cur_scale, s_cur_filter,
                                       s_display_mode, s_aspect_mode);
    SR_LOG_INFO("platform: settings scale=%d filter=%d display=%d aspect=%d integer=%d speed=%d show_fps=%d mouse_aim=%d wide_view=%d assault_auto=%d shader=%s hdr=%d weather=%d sharpen=%d/%d enhanced_music=%d enhanced_sound=%d music_volume=%d sound_volume=%d",
                s_cur_scale, s_cur_filter, s_display_mode, s_aspect_mode,
                s_integer_scale, s_speed, s_show_fps, s_mouse_aim, s_wide_view,
                s_assault_auto,
                s_shader_name[0] ? s_shader_name : "none", s_hdr, s_weather,
                s_sharpen, s_sharpen_level, s_enhanced_music, s_enhanced_sound,
                s_music_volume, s_sound_volume);
    if (s_cur_scale != scale) {
        SDL_SetWindowSize(s_window, current_render_width() * s_cur_scale / 2,
                                    SNES_RENDER_HEIGHT * s_cur_scale / 2);
    }
    if (s_cur_filter != 1) recreate_texture(s_cur_filter);

    s_frame_start = SDL_GetPerformanceCounter();
    return true;
}

void platform_apply_game_display_mode(void) {
    if (s_headless || !s_window || !s_renderer) return;
    apply_window_mode(s_window, s_display_mode, s_cur_scale);
}

static bool pause_slot_save(void *user, int slot) {
    (void)user;
    if (!snesrecomp_rom_loaded()) return false;
    return snesrecomp_save_slot(slot);
}

static bool pause_slot_load(void *user, int slot) {
    (void)user;
    if (!snesrecomp_rom_loaded()) return false;
    bool ok = snesrecomp_load_slot(slot);
    if (ok) {
        s_launcher_loaded_slot = true;
        if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE) {
            char msg[48];
            snprintf(msg, sizeof(msg), "QUICK LOADED %d",
                     slot - SNESRECOMP_QUICKSAVE_SLOT_BASE + 1);
            show_quick_osd(msg);
        }
    }
    return ok;
}

static void pause_slot_info(void *user, int slot, bool *exists,
                            char *label, int label_size) {
    (void)user;
    *exists = snesrecomp_savestate_slot_exists(slot);
    snesrecomp_savestate_slot_label(slot, label, label_size);
}

static bool launcher_extract_rom(void *user, const char *rom_path,
                                 char *message, size_t message_size) {
    (void)user;
    return snesrecomp_extract_rom_data(rom_path, message, message_size);
}

#ifndef _WIN32
#include <sys/stat.h>
#include <unistd.h>
#include <sys/wait.h>

static bool picker_file_executable(const char *path) {
    struct stat st;
    return path && *path && stat(path, &st) == 0 &&
           (st.st_mode & S_IXUSR) && access(path, X_OK) == 0;
}

static bool picker_find_exe(const char *name, char *out, size_t out_size) {
    const char *path = getenv("PATH");
    size_t nlen = strlen(name);
    while (path && *path) {
        const char *end = strchr(path, ':');
        size_t dlen = end ? (size_t)(end - path) : strlen(path);
        if (dlen + 1 + nlen + 1 < out_size) {
            memcpy(out, path, dlen);
            out[dlen] = '/';
            memcpy(out + dlen + 1, name, nlen + 1);
            if (picker_file_executable(out)) return true;
        }
        if (!end) break;
        path = end + 1;
    }
    static const char *fallback_dirs[] = {
        "/usr/bin", "/usr/local/bin", "/bin", "/opt/homebrew/bin", NULL
    };
    for (int i = 0; fallback_dirs[i]; i++) {
        int n = snprintf(out, out_size, "%s/%s", fallback_dirs[i], name);
        if (n > 0 && (size_t)n < out_size && picker_file_executable(out))
            return true;
    }
    return false;
}

static void picker_shell_quote(char *dst, size_t dst_size, const char *src) {
    size_t n = 0;
    if (dst_size == 0) return;
    if (n + 1 < dst_size) dst[n++] = '\'';
    for (const char *p = src; p && *p && n + 5 < dst_size; p++) {
        if (*p == '\'') {
            memcpy(dst + n, "'\\''", 4);
            n += 4;
        } else {
            dst[n++] = *p;
        }
    }
    if (n + 1 < dst_size) dst[n++] = '\'';
    dst[n] = '\0';
}

static int picker_run_command(const char *cmd, char *path_out, size_t path_out_size) {
    FILE *p = popen(cmd, "r");
    if (!p) return 0;
    char buf[PATH_MAX * 2];
    size_t used = 0;
    while (used + 1 < sizeof(buf)) {
        size_t got = fread(buf + used, 1, sizeof(buf) - 1 - used, p);
        used += got;
        if (got == 0) break;
    }
    int status = pclose(p);
    while (used > 0 && (buf[used - 1] == '\n' || buf[used - 1] == '\r'))
        buf[--used] = '\0';
    if (used == 0 && status != 0) return -1; /* cancelled / no selection */
    if (used == 0) return -1;
    if (path_out_size == 0) return -1;
    if (used >= path_out_size) used = path_out_size - 1;
    memcpy(path_out, buf, used);
    path_out[used] = '\0';
    return 1;
}
#endif

static int launcher_pick_rom(void *user, char *path_out, size_t path_out_size) {
    (void)user;
    if (!path_out || path_out_size == 0) return 0;
#ifdef _WIN32
    char file[MAX_PATH] = {0};
    OPENFILENAMEA ofn;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = "Shadowrun ROM (*.smc;*.sfc)\0*.smc;*.sfc\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = "Extract Shadowrun ROM";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameA(&ofn)) return -1;
    snprintf(path_out, path_out_size, "%s", file);
    return 1;
#else
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) snprintf(cwd, sizeof(cwd), ".");
    char qcwd[PATH_MAX * 2 + 2];
    picker_shell_quote(qcwd, sizeof(qcwd), cwd);
    char exe[PATH_MAX], qexe[PATH_MAX * 2 + 2];
    char cmd[PATH_MAX * 5 + 256];
#ifdef __APPLE__
    (void)qcwd;
    snprintf(cmd, sizeof(cmd),
             "osascript -e 'POSIX path of (choose file with prompt \"Extract Shadowrun ROM\")' 2>/dev/null");
    return picker_run_command(cmd, path_out, path_out_size);
#else
    if (picker_find_exe("zenity", exe, sizeof(exe))) {
        picker_shell_quote(qexe, sizeof(qexe), exe);
        snprintf(cmd, sizeof(cmd),
                 "%s --file-selection --title='Extract Shadowrun ROM' "
                 "--file-filter='Shadowrun ROM | *.smc *.sfc' --filename=%s/ 2>/dev/null",
                 qexe, qcwd);
        return picker_run_command(cmd, path_out, path_out_size);
    }
    if (picker_find_exe("kdialog", exe, sizeof(exe))) {
        picker_shell_quote(qexe, sizeof(qexe), exe);
        snprintf(cmd, sizeof(cmd),
                 "%s --getopenfilename %s/ 'Shadowrun ROM (*.smc *.sfc)' "
                 "--title 'Extract Shadowrun ROM' 2>/dev/null", qexe, qcwd);
        return picker_run_command(cmd, path_out, path_out_size);
    }
    if (picker_find_exe("yad", exe, sizeof(exe))) {
        picker_shell_quote(qexe, sizeof(qexe), exe);
        snprintf(cmd, sizeof(cmd),
                 "%s --file-selection --title='Extract Shadowrun ROM' "
                 "--file-filter='Shadowrun ROM | *.smc *.sfc' --filename=%s/ 2>/dev/null",
                 qexe, qcwd);
        return picker_run_command(cmd, path_out, path_out_size);
    }
    /* No native dialog helper found: report unavailable. */
    return 0;
#endif
#endif
}

static bool show_launcher_internal(bool resume_mode) {
    if (s_headless || !s_window || !s_renderer) return true;
    /* The game hides the OS pointer while the mouse-driven in-game cursor is
     * active; restore it for launcher/pause-menu navigation. */
    SDL_ShowCursor(SDL_ENABLE);
    /* The startup launcher stays a normal window. The in-game pause menu opens
     * over the existing game window instead, keeping the game visible behind
     * it and applying setting changes live. */
    if (!resume_mode)
        apply_window_mode(s_window, SNES_DISPLAY_WINDOWED, s_launcher_scale);
    if (s_audio_dev > 0) SDL_PauseAudioDevice(s_audio_dev, 1);
    s_mouse_wheel_steps = 0;
    s_mouse_left_clicks = 0;
    s_mouse_right_clicks = 0;
    s_mouse_middle_clicks = 0;
    int scale = s_cur_scale;
    int filter = s_cur_filter;
    int display_mode = s_display_mode;
    int aspect_mode = s_aspect_mode;
    int speed = s_speed;
    int show_fps = s_show_fps;
    int mouse_aim = s_mouse_aim;
    int wide_view = s_wide_view;
    int assault_auto = s_assault_auto;
    int hdr = s_hdr;
    int weather = s_weather;
    int integer_scale = s_integer_scale;
    int sharpen = s_sharpen;
    int sharpen_level = s_sharpen_level;
    int enhanced_music = s_enhanced_music;
    int enhanced_sound = effective_enhanced_sound();
    int music_volume = effective_music_volume();
    int sound_volume = effective_sound_volume();
    char shader[PLATFORM_SHADER_NAME_MAX];
    snprintf(shader, sizeof(shader), "%s", s_shader_name);
    s_launcher_loaded_slot = false;
    LauncherSlotOps slot_ops = {
        .user = NULL,
        .save = pause_slot_save,
        .load = pause_slot_load,
        .info = pause_slot_info,
    };
    LauncherExtractOps extract_ops = {
        .user = NULL,
        .extract = launcher_extract_rom,
        .pick_file = launcher_pick_rom,
    };
    LauncherChoice choice = launcher_screen_show(
        s_window, s_renderer, &scale, &filter, &display_mode, &aspect_mode,
        &speed, &show_fps, &mouse_aim, &wide_view, &assault_auto,
        &hdr, &weather, &integer_scale,
        &sharpen, &sharpen_level, &enhanced_music, &enhanced_sound,
        &music_volume, &sound_volume,
        shader, (int)sizeof(shader), resume_mode,
        resume_mode ? pause_live_update : startup_volume_live_update, NULL,
        &slot_ops, &extract_ops);
    /* The launcher uses raw key events only; make sure returning to the game
     * leaves SDL's text input/IME disabled so held letters stay raw input. */
    SDL_StopTextInput();
    apply_audio_volume_settings(music_volume, sound_volume);
    apply_enhanced_sound_setting(enhanced_sound);
    if (s_audio_dev > 0) SDL_PauseAudioDevice(s_audio_dev, 0);
    s_mouse_wheel_steps = 0;
    s_mouse_left_clicks = 0;
    s_mouse_right_clicks = 0;
    s_mouse_middle_clicks = 0;
    s_show_fps = show_fps ? 1 : 0;
    s_mouse_aim = mouse_aim ? 1 : 0;
    s_assault_auto = assault_auto ? 1 : 0;

    reset_fps_window();
    if (s_launcher_loaded_slot) {
        /* Loading a slot resets gameplay speed to 1X; don't let the launcher's
         * pre-load local UI value override that reset. */
        platform_reset_speed();
        speed = 1;
    } else {
        set_speed_runtime(speed);
        s_present_phase = 0;
    }
    s_launcher_loaded_slot = false;
    if (choice != LAUNCHER_CHOICE_START) {
        s_wide_view = wide_view ? 1 : 0;
        snesrecomp_set_wide_view(wide_view != 0);
        apply_shader_choice(shader);
        shader_gl_set_hdr(hdr != 0);
        s_hdr = hdr ? 1 : 0;
        shader_gl_set_weather(weather != 0);
        s_weather = weather ? 1 : 0;
        s_integer_scale = integer_scale ? 1 : 0;
        if (sharpen_level < 0) sharpen_level = 0;
        if (sharpen_level > 100) sharpen_level = 100;
        shader_gl_set_sharpen(sharpen != 0, sharpen_level);
        s_sharpen = sharpen ? 1 : 0;
        s_sharpen_level = sharpen_level;
        apply_enhanced_music_setting(enhanced_music);
        menu_overlay_set_graphics_settings(scale, filter, display_mode,
                                           aspect_mode);
        config_save_graphics();
        return false;
    }
    apply_live_graphics(scale, filter, display_mode, aspect_mode, integer_scale,
                        wide_view, shader, hdr, weather, sharpen,
                        sharpen_level, true);
    apply_enhanced_music_setting(enhanced_music);
    config_save_graphics();
    if (!resume_mode) platform_apply_game_display_mode();
    s_frame_start = SDL_GetPerformanceCounter();
    return true;
}

bool platform_show_launcher(void) {
    return show_launcher_internal(false);
}

const char *platform_executable_path(char *out, size_t out_size) {
    if (!out || out_size == 0) return NULL;
    out[0] = '\0';
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)out_size);
    if (n == 0 || n >= (DWORD)out_size) {
        out[0] = '\0';
        return NULL;
    }
    return out;
#elif defined(__APPLE__)
    /* macOS has no /proc/self/exe; dyld provides the running executable's
     * path.  Resolve symlinks so the updater replaces the real binary and
     * restarts from the package directory rather than through a link. */
    char buf[PATH_MAX];
    uint32_t size = (uint32_t)sizeof(buf);
    if (_NSGetExecutablePath(buf, &size) != 0) return NULL;
    buf[sizeof(buf) - 1] = '\0';
    char resolved[PATH_MAX];
    const char *path = buf;
    if (realpath(buf, resolved) != NULL) path = resolved;
    size_t len = strlen(path);
    if (len == 0 || len >= out_size) return NULL;
    memcpy(out, path, len + 1);
    return out;
#else
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return NULL;
    buf[n] = '\0';
    if ((size_t)n >= out_size) return NULL;
    snprintf(out, out_size, "%s", buf);
    return out;
#endif
}

bool platform_open_url(const char *url) {
    if (!url || !*url || s_headless) return false;
#if SDL_VERSION_ATLEAST(2, 0, 14)
    if (SDL_OpenURL(url) == 0) return true;
#endif
#ifdef _WIN32
    HINSTANCE h = ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
    return (intptr_t)h > 32;
#else
    char cmd[512];
#if defined(__APPLE__)
    snprintf(cmd, sizeof(cmd), "open '%s' >/dev/null 2>&1 &", url);
#else
    snprintf(cmd, sizeof(cmd), "xdg-open '%s' >/dev/null 2>&1 &", url);
#endif
    return system(cmd) == 0;
#endif
}

void platform_present_frame(const uint8_t *framebuffer) {
    if (s_headless && framebuffer) { headless_capture(framebuffer); return; }
    if (!s_texture || !framebuffer) return;

    /* Count every game frame, including fast-forward frames that are not
     * presented, so the FPS badge reflects the actual game clock rate. */
    fps_tick();

    /* Fast-forward: game logic runs at 2x/3x, but only every Nth frame is
     * presented (keeping the display/VSync at ~60 Hz and avoiding contention). */
    if (s_speed > 1) {
        bool present = (s_present_phase % (unsigned)s_speed) == 0;
        s_present_phase++;
        if (!present && !s_screenshot_requested) return;
    }

    /* Apply live graphics-setting changes from the ImGui menu overlay when it
     * is actually enabled (the stub returns fixed defaults). */
    int fbw = snesrecomp_framebuffer_width();
    if (menu_overlay_is_enabled()) {
        int want_scale = menu_overlay_get_scale();
        if (want_scale != s_cur_scale) {
            s_cur_scale = want_scale;
            SDL_SetWindowSize(s_window, current_render_width() * s_cur_scale / 2,
                                        SNES_RENDER_HEIGHT * s_cur_scale / 2);
        }
        int want_filter = menu_overlay_get_filter();
        if (want_filter != s_cur_filter) recreate_texture(want_filter);
    }

    memcpy(s_last_frame, framebuffer, (size_t)fbw * SNES_RENDER_HEIGHT * 4);
    s_have_last_frame = true;
    SDL_UpdateTexture(s_texture, NULL, framebuffer,
                      fbw * 4);

    int menu_h = menu_overlay_get_menubar_height();
    render_game_scene(menu_h);
    if (!menu_overlay_is_active()) {
        int out_w = 0, out_h = 0;
        SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
        SDL_Rect game_dst = game_destination_rect(out_w, out_h, menu_h);
        int rx, ry, rw, rh;
        snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
        runner_hud_draw(s_renderer, &game_dst, rw / 2, rh / 2);
    }
    menu_overlay_render(s_renderer);   /* ImGui menu on top (no-op when disabled) */
    draw_toast();                      /* screenshot toast above the game */
    draw_status_indicators();          /* speed/FPS badges, bottom-right */
    draw_quick_osd();                  /* quick save/load message, bottom-left */
    SDL_SetRenderDrawColor(s_renderer, 0, 0, 0, 255);   /* restore */
    SDL_RenderPresent(s_renderer);

    /* Take screenshot after present */
    if (s_screenshot_requested) {
        s_screenshot_requested = false;
        take_screenshot();
    }
}

/* Procedural rain ambience for the Weather effect: muted multi-band wash,
 * slow random swells/gusts, airy variation and occasional soft droplet
 * ticks.  All state is static so the sound stays continuous across
 * per-frame audio queues. */
#define RAIN_TICK_VOICES 4
typedef struct RainTick {
    int remaining;
    int total;
    float phase;
    float inc;
    float amp;
    float gl;
    float gr;
    float noise_mix;
    uint32_t seed;
} RainTick;

static uint32_t s_rain_rng_l = 0x9E3779B9u;
static uint32_t s_rain_rng_r = 0xA341316Cu;
static uint32_t s_rain_rng_t = 0x51ED270Bu;
static uint32_t s_rain_rng_m = 0xC2B2AE35u;
static float s_rain_low_l = 0.0f, s_rain_low_r = 0.0f;
static float s_rain_mid_l = 0.0f, s_rain_mid_r = 0.0f;
static float s_rain_air_l = 0.0f, s_rain_air_r = 0.0f;
static float s_rain_swell = 1.0f, s_rain_swell_target = 1.0f;
static int s_rain_swell_timer = 0;
static float s_rain_gust_l = 1.0f, s_rain_gust_r = 1.0f;
static float s_rain_gust_tl = 1.0f, s_rain_gust_tr = 1.0f;
static int s_rain_gust_timer = 0;
static float s_rain_airmod_l = 1.0f, s_rain_airmod_r = 1.0f;
static float s_rain_airmod_tl = 1.0f, s_rain_airmod_tr = 1.0f;
static int s_rain_air_timer = 0;
static float s_rain_fade = 0.0f;
static int s_rain_tick_timer = 200;
static RainTick s_rain_ticks[RAIN_TICK_VOICES];

static inline uint32_t rain_xorshift(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static inline float rain_noise(uint32_t *state) {
    uint32_t x = rain_xorshift(state);
    return (float)(int32_t)x * (1.0f / 2147483648.0f);
}

static void rain_sound_mix(int16_t *mix, int frames) {
    if (!mix || frames <= 0) return;
    float volume = (float)effective_sound_volume() / 100.0f;
    if (volume <= 0.0f) return;

    const float two_pi = 6.28318530718f;
    const float rate = 32040.0f;
    const float fade_step = 1.0f / (rate * 0.50f);
    const float base_gain = 0.09f * volume;

    for (int i = 0; i < frames; i++) {
        float wl = rain_noise(&s_rain_rng_l);
        float wr = rain_noise(&s_rain_rng_r);
        s_rain_low_l += (wl - s_rain_low_l) * 0.012f;
        s_rain_low_r += (wr - s_rain_low_r) * 0.012f;
        s_rain_mid_l += (wl - s_rain_mid_l) * 0.075f;
        s_rain_mid_r += (wr - s_rain_mid_r) * 0.075f;
        s_rain_air_l += (wl - s_rain_air_l) * 0.16f;
        s_rain_air_r += (wr - s_rain_air_r) * 0.16f;

        if (s_rain_swell_timer-- <= 0) {
            s_rain_swell_timer = 12000 +
                (int)(fabsf(rain_noise(&s_rain_rng_m)) * 24000.0f);
            s_rain_swell_target = 0.76f +
                0.36f * fabsf(rain_noise(&s_rain_rng_m));
        }
        s_rain_swell += (s_rain_swell_target - s_rain_swell) * 0.00008f;

        if (s_rain_gust_timer-- <= 0) {
            s_rain_gust_timer = 3000 +
                (int)(fabsf(rain_noise(&s_rain_rng_m)) * 7000.0f);
            s_rain_gust_tl = 0.66f +
                0.55f * fabsf(rain_noise(&s_rain_rng_m));
            s_rain_gust_tr = 0.66f +
                0.55f * fabsf(rain_noise(&s_rain_rng_m));
        }
        s_rain_gust_l += (s_rain_gust_tl - s_rain_gust_l) * 0.0010f;
        s_rain_gust_r += (s_rain_gust_tr - s_rain_gust_r) * 0.0010f;

        if (s_rain_air_timer-- <= 0) {
            s_rain_air_timer = 900 +
                (int)(fabsf(rain_noise(&s_rain_rng_m)) * 3500.0f);
            s_rain_airmod_tl = 0.50f +
                0.80f * fabsf(rain_noise(&s_rain_rng_m));
            s_rain_airmod_tr = 0.50f +
                0.80f * fabsf(rain_noise(&s_rain_rng_m));
        }
        s_rain_airmod_l += (s_rain_airmod_tl - s_rain_airmod_l) * 0.0045f;
        s_rain_airmod_r += (s_rain_airmod_tr - s_rain_airmod_r) * 0.0045f;

        if (--s_rain_tick_timer <= 0) {
            float rr[5];
            for (int k = 0; k < 5; k++)
                rr[k] = fabsf(rain_noise(&s_rain_rng_t));
            int best = 0;
            for (int v = 1; v < RAIN_TICK_VOICES; v++) {
                if (s_rain_ticks[v].remaining < s_rain_ticks[best].remaining)
                    best = v;
            }
            RainTick *t = &s_rain_ticks[best];
            int dur = 180 + (int)(rr[4] * 900.0f);
            float freq, noise_mix;
            if (rr[4] > 0.72f) {
                freq = 420.0f + rr[1] * 900.0f;
                dur = (int)(dur * 1.4f);
                noise_mix = 0.25f + 0.30f * rr[0];
            } else {
                freq = 750.0f + rr[1] * 1700.0f;
                noise_mix = 0.22f + 0.38f * rr[0];
            }
            t->remaining = dur;
            t->total = dur;
            t->phase = 0.0f;
            t->inc = two_pi * freq / rate;
            t->amp = 0.018f + rr[2] * 0.030f;
            t->noise_mix = noise_mix;
            float pan = rain_noise(&s_rain_rng_t) * 0.85f;
            if (pan < -0.85f) pan = -0.85f;
            if (pan > 0.85f) pan = 0.85f;
            t->gl = sqrtf((1.0f - pan) * 0.5f);
            t->gr = sqrtf((1.0f + pan) * 0.5f);
            t->seed = rain_xorshift(&s_rain_rng_t);
            s_rain_tick_timer = 1200 + (int)(rr[0] * 3000.0f);
            if (rr[4] > 0.82f)
                s_rain_tick_timer = (int)(s_rain_tick_timer * 0.45f);
            if (s_rain_tick_timer < 1) s_rain_tick_timer = 1;
        }

        float tl = 0.0f, tr = 0.0f;
        for (int v = 0; v < RAIN_TICK_VOICES; v++) {
            RainTick *t = &s_rain_ticks[v];
            if (t->remaining <= 0) continue;
            float env = (float)t->remaining / (float)t->total;
            env *= env;
            int elapsed = t->total - t->remaining;
            if (elapsed < 48) env *= (float)elapsed / 48.0f;
            float nz = rain_noise(&t->seed);
            float s = (sinf(t->phase) * (1.0f - t->noise_mix) +
                       nz * t->noise_mix) * env * t->amp;
            tl += s * t->gl;
            tr += s * t->gr;
            t->phase += t->inc;
            t->inc *= 0.99995f;
            t->remaining--;
        }

        s_rain_fade += fade_step;
        if (s_rain_fade > 1.0f) s_rain_fade = 1.0f;
        float gain = base_gain * s_rain_fade;
        float body_l = (s_rain_low_l * 1.0f + s_rain_mid_l * 0.75f) *
                       s_rain_swell * s_rain_gust_l;
        float body_r = (s_rain_low_r * 1.0f + s_rain_mid_r * 0.75f) *
                       s_rain_swell * s_rain_gust_r;
        float air_l = s_rain_air_l * 0.42f * s_rain_swell *
                      s_rain_airmod_l;
        float air_r = s_rain_air_r * 0.42f * s_rain_swell *
                      s_rain_airmod_r;
        float l = (body_l + air_l + tl) * gain;
        float r = (body_r + air_r + tr) * gain;
        int il = (int)(l * 32767.0f + (l >= 0.0f ? 0.5f : -0.5f));
        int ir = (int)(r * 32767.0f + (r >= 0.0f ? 0.5f : -0.5f));
        int sl = (int)mix[i * 2] + il;
        int sr = (int)mix[i * 2 + 1] + ir;
        if (sl > 32767) sl = 32767;
        else if (sl < -32768) sl = -32768;
        if (sr > 32767) sr = 32767;
        else if (sr < -32768) sr = -32768;
        mix[i * 2] = (int16_t)sl;
        mix[i * 2 + 1] = (int16_t)sr;
    }
}

void platform_queue_audio(const int16_t *samples, int sample_count) {
    /* Restore any temporary SFX tweak after this frame's APU catch-up
     * consumed the SPC command (headless/scripted runs included). */
    enhanced_sfx_tweak_restore();
    if (s_audio_dev > 0 && samples && sample_count > 0) {
        sync_audio_output_volumes();
        if (s_enh_sync_pending) enhanced_sync_from_apu();
        static int16_t mixed[4096 * 2];
        const int16_t *play_samples = samples;
        int play_frames = sample_count;
        bool use_mixed = false;
        if (sample_count <= (int)(sizeof(mixed) / (2 * sizeof(mixed[0])))) {
            bool sound_fx = effective_enhanced_sound() != 0;
            if (sound_fx != s_enh_sound_filter_on) {
                s_enh_sound_filter_on = sound_fx;
                enhanced_sound_reset_filter();
            }
            if (sound_fx) {
                enhanced_sound_process(samples, mixed, sample_count);
                use_mixed = true;
            }
            if (s_enh_active) {
                if (!use_mixed) {
                    memcpy(mixed, samples,
                           (size_t)sample_count * 2 * sizeof(int16_t));
                }
                enhanced_music_mix(mixed, sample_count);
                use_mixed = true;
            }
            /* The rain visuals live in the Weather post-process pass; add
             * matching procedural rain ambience whenever Weather is active. */
            if (shader_gl_active() && shader_gl_weather_enabled()) {
                if (!use_mixed) {
                    memcpy(mixed, samples,
                           (size_t)sample_count * 2 * sizeof(int16_t));
                    use_mixed = true;
                }
                rain_sound_mix(mixed, sample_count);
            }
        }
        if (use_mixed) play_samples = mixed;
        /* Keep only ~24 ms queued (plus the device buffer).  The old limit
         * was 32040 * 2 * 2 * 4 bytes = four seconds of samples, not four
         * frames, so clock drift accumulated into multi-second audio lag. */
        const uint32_t target_bytes = (uint32_t)(32040 * 2 * 2 * 24 / 1000);
        uint32_t queued = SDL_GetQueuedAudioSize(s_audio_dev);
        if (queued > target_bytes) {
            uint32_t excess = queued - target_bytes;
            uint32_t wait_ms = (uint32_t)(((uint64_t)excess * 1000u) /
                                          (32040u * 2u * 2u));
            if (wait_ms > 100u) wait_ms = 100u;
            if (wait_ms > 0u) SDL_Delay(wait_ms);
            queued = SDL_GetQueuedAudioSize(s_audio_dev);
        }
        if (queued < target_bytes * 2u) {
            float vol = menu_overlay_get_volume();   /* 1.0 when menu disabled */
            static int16_t fast[4096 * 2];
            const int16_t *src = play_samples;
            int out_frames = play_frames;

            /* Keep the audio device fed at its real rate while the game clock
             * runs faster: decimate by the speed factor (classic fast-forward
             * pitch-up) instead of letting the SDL queue run away. */
            if (s_speed > 1) {
                out_frames = play_frames / s_speed;
                if (out_frames < 1) out_frames = 1;
                int max_frames = (int)(sizeof(fast) / (2 * sizeof(fast[0])));
                if (out_frames > max_frames) out_frames = max_frames;
                for (int f = 0; f < out_frames; f++) {
                    int si = f * s_speed;
                    if (si >= play_frames) si = play_frames - 1;
                    fast[f * 2] = play_samples[si * 2];
                    fast[f * 2 + 1] = play_samples[si * 2 + 1];
                }
                src = fast;
            }

            int n = out_frames * 2;
            if (vol >= 0.999f) {
                SDL_QueueAudio(s_audio_dev, src,
                               (uint32_t)(n * sizeof(int16_t)));
            } else {
                /* Scale by master volume into a temp buffer. */
                static int16_t scaled[4096 * 2];
                if (n > (int)(sizeof(scaled) / sizeof(scaled[0])))
                    n = (int)(sizeof(scaled) / sizeof(scaled[0]));
                for (int i = 0; i < n; i++) scaled[i] = (int16_t)((int)src[i] * vol);
                SDL_QueueAudio(s_audio_dev, scaled, (uint32_t)(n * sizeof(int16_t)));
            }
        }
    }
}

/* Mouse motion accumulator (defined in input.c) */
extern void recomp_input_accumulate_mouse(int dx, int dy);

bool platform_poll_events(void) {
    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        /* Let the ImGui menu see every event first; if it captured the event
         * (typing in a field, rebinding, clicking a menu) the game ignores it. */
        int consumed = menu_overlay_process_event(&ev);
        switch (ev.type) {
        case SDL_QUIT:
            return false;
        case SDL_KEYDOWN:
            if (!consumed) {
                /* Esc opens the pause/launcher menu (not quit). */
                if (ev.key.keysym.sym == SDLK_ESCAPE) {
                    s_launcher_requested = true;
                    break;
                }
                /* Speed tiers: F1 = 1X, F2 = 2X, F3 = 3X. */
                if (!ev.key.repeat) {
                    if (ev.key.keysym.sym == SDLK_F1) platform_set_speed(1);
                    if (ev.key.keysym.sym == SDLK_F2) platform_set_speed(2);
                    if (ev.key.keysym.sym == SDLK_F3) platform_set_speed(3);
                }
                /* F5 quick-saves to the next cycling quick slot (1->2->3->1);
                 * F9 loads the most recent quick save. */
                if (!ev.key.repeat) {
                    if (ev.key.keysym.sym == SDLK_F5) {
                        int quick = snesrecomp_quick_save();
                        if (quick > 0) {
                            char msg[48];
                            snprintf(msg, sizeof(msg), "QUICK SAVED %d", quick);
                            show_quick_osd(msg);
                        } else {
                            show_quick_osd("QUICK SAVE FAILED");
                        }
                    }
                    if (ev.key.keysym.sym == SDLK_F9) {
                        if (snesrecomp_savestate_quick_latest() < 0) {
                            show_quick_osd("NO QUICK SAVE");
                        } else {
                            int quick = snesrecomp_quick_load();
                            if (quick > 0) {
                                char msg[48];
                                snprintf(msg, sizeof(msg), "QUICK LOADED %d", quick);
                                show_quick_osd(msg);
                            } else {
                                show_quick_osd("QUICK LOAD FAILED");
                            }
                        }
                    }
                }
                if (ev.key.keysym.sym == SDLK_F12 && !ev.key.repeat)
                    s_screenshot_requested = true;
            }
            break;
        case SDL_MOUSEMOTION:
            if (!consumed)
                recomp_input_accumulate_mouse(ev.motion.xrel, ev.motion.yrel);
            break;
        case SDL_MOUSEBUTTONDOWN:
            if (!consumed) {
                if (ev.button.button == SDL_BUTTON_LEFT) {
                    if (s_mouse_left_clicks < 4) s_mouse_left_clicks++;
                } else if (ev.button.button == SDL_BUTTON_RIGHT) {
                    if (s_mouse_right_clicks < 4) s_mouse_right_clicks++;
                } else if (ev.button.button == SDL_BUTTON_MIDDLE) {
                    if (s_mouse_middle_clicks < 4) s_mouse_middle_clicks++;
                }
            }
            break;
        case SDL_MOUSEWHEEL:
            if (!consumed) {
                int dy = ev.wheel.y;
                /* sdl2-compat/SDL3 delivery can leave the integer Y at 0 and
                 * report the notch in the precise float field instead. */
                if (dy == 0) {
                    if (ev.wheel.preciseY > 0.0f) dy = 1;
                    else if (ev.wheel.preciseY < 0.0f) dy = -1;
                }
                if (ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
                if (dy > 0) s_mouse_wheel_steps++;
                else if (dy < 0) s_mouse_wheel_steps--;
                if (s_mouse_wheel_steps > 8) s_mouse_wheel_steps = 8;
                if (s_mouse_wheel_steps < -8) s_mouse_wheel_steps = -8;
            }
            break;
        default:
            break;
        }
    }
    if (s_launcher_requested) {
        s_launcher_requested = false;
        if (!show_launcher_internal(true)) return false;
    }
    if (menu_overlay_quit_requested()) return false;
    return true;
}

void platform_frame_sync(void) {
    if (s_headless) return;   /* run as fast as the host allows */
    uint64_t now = SDL_GetPerformanceCounter();
    double elapsed_ms = (double)(now - s_frame_start) * 1000.0
                        / (double)SDL_GetPerformanceFrequency();
    double target_ms = FRAME_TIME_MS / (double)s_speed;
    double remaining = target_ms - elapsed_ms;
    if (remaining > 1.0) {
        SDL_Delay((uint32_t)(remaining - 0.5));
    }
    s_frame_start = SDL_GetPerformanceCounter();
}

void platform_request_screenshot(void) {
    s_screenshot_requested = true;
}

bool platform_mouse_to_snes(int *x, int *y) {
    /* A scripted mouse IS the pointer; the real cursor is irrelevant here (and
     * would make headless runs depend on where the user happened to leave it). */
    if (recomp_input_mouse_script_active()) return recomp_input_mouse_script_pointer(x, y);
    if (!s_renderer || !s_window) return false;

    int mx, my;
    SDL_GetMouseState(&mx, &my);

    /* SDL_GetMouseState is in window coordinates; the destination rect below is
     * in renderer output coordinates. They differ on HiDPI displays. */
    int win_w = 0, win_h = 0, out_w = 0, out_h = 0;
    SDL_GetWindowSize(s_window, &win_w, &win_h);
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    if (win_w <= 0 || win_h <= 0 || out_w <= 0 || out_h <= 0) return false;
    mx = mx * out_w / win_w;
    my = my * out_h / win_h;

    /* Same destination rect present_frame draws the game into. */
    int menu_h = menu_overlay_get_menubar_height();
    SDL_Rect dst = game_destination_rect(out_w, out_h, menu_h);
    if (dst.w <= 0 || dst.h <= 0) return false;
    if (mx < dst.x || mx >= dst.x + dst.w ||
        my < dst.y || my >= dst.y + dst.h) return false;

    /* The source rect is the active picture at 2x (512x448 for 224 NTSC lines),
     * so halving gives SNES pixels. */
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int snes_w = rw / 2, snes_h = rh / 2;
    if (snes_w <= 0 || snes_h <= 0) return false;

    int sx = (mx - dst.x) * snes_w / dst.w;
    int sy = (my - dst.y) * snes_h / dst.h;
    if (sx < 0) sx = 0; else if (sx >= snes_w) sx = snes_w - 1;
    if (sy < 0) sy = 0; else if (sy >= snes_h) sy = snes_h - 1;

    /* Wide View exposes 48 extra columns on each side. Return the host pointer
     * in that full logical 0..351 space; the mouse layer maps the game's own
     * cursor/sprite coordinate separately. */
    if (snesrecomp_wide_view_enabled()) {
        if (sx < 0) sx = 0; else if (sx >= 352) sx = 351;
    } else {
        if (sx < 0) sx = 0; else if (sx >= 256) sx = 255;
    }

    *x = sx;
    *y = sy;
    return true;
}

int platform_mouse_wheel_take(void) {
    int v = s_mouse_wheel_steps;
    s_mouse_wheel_steps = 0;
    return v;
}

int platform_mouse_left_take(void) {
    int v = s_mouse_left_clicks;
    s_mouse_left_clicks = 0;
    return v;
}

int platform_mouse_right_take(void) {
    int v = s_mouse_right_clicks;
    s_mouse_right_clicks = 0;
    return v;
}

int platform_mouse_middle_take(void) {
    int v = s_mouse_middle_clicks;
    s_mouse_middle_clicks = 0;
    return v;
}

void platform_shutdown(void) {
    SR_LOG_INFO("platform: shutdown");
    if (s_record_pipe) {
#ifdef _WIN32
        _pclose(s_record_pipe);
#else
        pclose(s_record_pipe);
#endif
        s_record_pipe = NULL;
    }
    menu_overlay_shutdown();

    if (s_toast_tex) SDL_DestroyTexture(s_toast_tex);
    s_toast_tex = NULL;

#ifdef SNESRECOMP_HAS_TTF
    if (s_font) TTF_CloseFont(s_font);
    s_font = NULL;
    TTF_Quit();
#endif

    platform_launcher_music_stop();
    enhanced_music_stop();
    if (s_ui_audio_dev > 0) {
        SDL_CloseAudioDevice(s_ui_audio_dev);
        s_ui_audio_dev = 0;
    }
    if (s_audio_dev > 0) {
        SDL_CloseAudioDevice(s_audio_dev);
        s_audio_dev = 0;
    }
    shader_gl_shutdown();
    runner_hud_shutdown();
    if (s_texture)  SDL_DestroyTexture(s_texture);
    if (s_renderer) SDL_DestroyRenderer(s_renderer);
    if (s_window)   SDL_DestroyWindow(s_window);
    SDL_Quit();
    s_texture  = NULL;
    s_renderer = NULL;
    s_window   = NULL;
}
