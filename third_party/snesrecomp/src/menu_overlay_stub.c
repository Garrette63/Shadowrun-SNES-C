/*
 * menu_overlay_stub.c — no-op implementation used when SNESRECOMP_MENU is OFF
 * (e.g. consumers that don't want the ImGui dependency). Keeps platform_sdl.c
 * and input.c linking with sensible defaults (no overlay, default bindings).
 */
#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/input.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SMK_BTN_COUNT 12
#define SMK_CONFIG_PATH "smk_config.ini"
static const char *kBtnNames[SMK_BTN_COUNT] = {
    "B", "Y", "Select", "Start", "Up", "Down",
    "Left", "Right", "A", "X", "L", "R"
};
/* Default keyboard bindings (P1 WASD/mouse layout; P2 right-hand cluster). */
static const int kDefaultKey[2][SMK_BTN_COUNT] = {
    { -1, -1, 224, 43, 26, 22, 4, 7, -1, -1, 20, 8 },
    { 14, 13, 228, 88, 96, 93, 92, 94, 15, 12, 24, 18 }
};
/* SDL_GameControllerButton mapping. */
static const int kDefaultPad[SMK_BTN_COUNT] = {
    0, 2, 4, 6, 11, 12, 13, 14, 1, 3, 9, 10
};
static int s_key[2][SMK_BTN_COUNT] = {
    { -1, -1, 224, 43, 26, 22, 4, 7, -1, -1, 20, 8 },
    { 14, 13, 228, 88, 96, 93, 92, 94, 15, 12, 24, 18 }
};
static int s_pad[2][SMK_BTN_COUNT] = {
    { 0, 2, 4, 6, 11, 12, 13, 14, 1, 3, 9, 10 },
    { 0, 2, 4, 6, 11, 12, 13, 14, 1, 3, 9, 10 }
};

static int btn_index(const char *name) {
    for (int i = 0; i < SMK_BTN_COUNT; i++)
        if (!strcmp(name, kBtnNames[i])) return i;
    return -1;
}

/* One key (or pad button) can only drive one SNES button per player.  When a
 * newly bound key was already assigned to another button, clear that older
 * assignment (latest binding wins) instead of leaving a duplicate that would
 * press two SNES buttons at once. */
static void stub_assign_key(int p, int bi, int scancode) {
    if (p < 0 || p > 1 || bi < 0 || bi >= SMK_BTN_COUNT) return;
    if (scancode >= 0) {
        for (int i = 0; i < SMK_BTN_COUNT; i++)
            if (i != bi && s_key[p][i] == scancode) s_key[p][i] = -1;
    }
    s_key[p][bi] = scancode;
}

static void stub_assign_pad(int p, int bi, int button) {
    if (p < 0 || p > 1 || bi < 0 || bi >= SMK_BTN_COUNT) return;
    if (button >= 0) {
        for (int i = 0; i < SMK_BTN_COUNT; i++)
            if (i != bi && s_pad[p][i] == button) s_pad[p][i] = -1;
    }
    s_pad[p][bi] = button;
}

static void load_bindings(void) {
    FILE *f = fopen(SMK_CONFIG_PATH, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        char key[80];
        int val = 0;
        if (sscanf(line, "%79[^=]=%d", key, &val) != 2) continue;
        if (key[0] != 'p' || (key[1] != '1' && key[1] != '2') || key[2] != '_')
            continue;
        int p = key[1] - '1';
        const char *rest = key + 3;
        int bi = -1;
        if (!strncmp(rest, "key_", 4)) bi = btn_index(rest + 4);
        else if (!strncmp(rest, "pad_", 4)) bi = btn_index(rest + 4);
        if (bi < 0) continue;
        if (!strncmp(rest, "key_", 4)) stub_assign_key(p, bi, val);
        else stub_assign_pad(p, bi, val);
    }
    fclose(f);
}

static void save_bindings(void) {
    const char *tmp = SMK_CONFIG_PATH ".tmp";
    FILE *in = fopen(SMK_CONFIG_PATH, "r");
    FILE *out = fopen(tmp, "w");
    if (!out) { if (in) fclose(in); return; }
    int seen[2][2][SMK_BTN_COUNT];
    memset(seen, 0, sizeof(seen));
    if (in) {
        char line[256];
        while (fgets(line, sizeof(line), in)) {
            char key[80]; int val = 0;
            bool ours = false;
            if (sscanf(line, "%79[^=]=%d", key, &val) == 2 &&
                key[0] == 'p' && (key[1] == '1' || key[1] == '2') && key[2] == '_') {
                int p = key[1] - '1';
                const char *rest = key + 3;
                int which = !strncmp(rest, "key_", 4) ? 0 : (!strncmp(rest, "pad_", 4) ? 1 : -1);
                int bi = which >= 0 ? btn_index(rest + 4) : -1;
                if (bi >= 0) {
                    if (p == 0 && !seen[0][which][bi])
                        fprintf(out, "p1_%s_%s=%d\n",
                                which == 0 ? "key" : "pad", kBtnNames[bi],
                                which == 0 ? s_key[0][bi] : s_pad[0][bi]);
                    if (p == 0) seen[0][which][bi] = 1;
                    ours = true;
                }
            }
            if (!ours) fputs(line, out);
        }
        fclose(in);
    }
    for (int p = 0; p < 1; p++)
        for (int i = 0; i < SMK_BTN_COUNT; i++) {
            if (!seen[p][0][i])
                fprintf(out, "p%d_key_%s=%d\n", p + 1, kBtnNames[i], s_key[p][i]);
            if (!seen[p][1][i])
                fprintf(out, "p%d_pad_%s=%d\n", p + 1, kBtnNames[i], s_pad[p][i]);
        }
    fclose(out);
    if (rename(tmp, SMK_CONFIG_PATH) != 0) {
        remove(SMK_CONFIG_PATH);
        rename(tmp, SMK_CONFIG_PATH);
    }
}

void  menu_overlay_init(struct SDL_Window *w, struct SDL_Renderer *r) { (void)w; (void)r; load_bindings(); }
void  menu_overlay_shutdown(void) {}
int   menu_overlay_is_enabled(void) { return 0; }
int   menu_overlay_process_event(const void *e) { (void)e; return 0; }
void  menu_overlay_render(struct SDL_Renderer *r) { (void)r; }
int   menu_overlay_is_active(void) { return 0; }
int   menu_overlay_get_menubar_height(void) { return 0; }
void  menu_overlay_get_bar_color(int *r, int *g, int *b) { *r = 0; *g = 0; *b = 0; }
int   menu_overlay_quit_requested(void) { return 0; }
int   menu_overlay_take_reset(void) { return 0; }
int   menu_overlay_take_save_state(void) { return 0; }
int   menu_overlay_take_load_state(void) { return 0; }
int   menu_overlay_get_scale(void) { return 3; }
int   menu_overlay_get_vsync(void) { return 1; }
int   menu_overlay_get_filter(void) { return 1; }
int   menu_overlay_get_display_mode(void) { return 0; }
int   menu_overlay_get_aspect_mode(void) { return 0; }
int   menu_overlay_get_scanlines(void) { return 0; }
int   menu_overlay_get_show_fps(void) { return 0; }
float menu_overlay_get_volume(void) { return 1.0f; }
int   menu_overlay_get_music_volume(void) { return -1; }
int   menu_overlay_get_sound_volume(void) { return -1; }
int   menu_overlay_get_enhanced_sound(void) { return -1; }
void  menu_overlay_set_audio_volumes(int music_percent, int sound_percent) {
    (void)music_percent; (void)sound_percent;
}
void  menu_overlay_set_enhanced_sound(int enabled) { (void)enabled; }
void  menu_overlay_set_graphics_settings(int scale, int filter,
                                         int display_mode, int aspect_mode) {
    (void)scale; (void)filter; (void)display_mode; (void)aspect_mode;
}

/* Default keyboard bindings (P1 snes9x-style; P2 right-hand cluster). */
int menu_overlay_key_for_button(int player, int idx) {
    if (idx < 0 || idx >= SMK_BTN_COUNT) return -1;
    if (player == 1) return s_key[0][idx];
    if (player == 2) return s_key[1][idx];
    return -1;
}
int menu_overlay_pad_button_for_button(int player, int idx) {
    if (idx < 0 || idx >= SMK_BTN_COUNT) return -1;
    if (player == 1) return s_pad[0][idx];
    if (player == 2) return s_pad[1][idx];
    return -1;
}
void menu_overlay_set_key_for_button(int player, int idx, int scancode) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return;
    stub_assign_key(player - 1, idx, scancode);
}
void menu_overlay_set_pad_button_for_button(int player, int idx, int button) {
    if (player < 1 || player > 2 || idx < 0 || idx >= SMK_BTN_COUNT) return;
    stub_assign_pad(player - 1, idx, button);
}
void menu_overlay_reset_bindings(int player) {
    if (player < 0 || player > 2) return;
    int first = (player == 1) ? 0 : (player == 2) ? 1 : 0;
    int last  = (player == 1) ? 0 : 1;
    for (int p = first; p <= last; p++)
        for (int i = 0; i < SMK_BTN_COUNT; i++) {
            s_key[p][i] = kDefaultKey[p][i];
            s_pad[p][i] = kDefaultPad[i];
        }
}
void menu_overlay_save_bindings(void) { save_bindings(); }
