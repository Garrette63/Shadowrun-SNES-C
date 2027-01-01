/*
 * launcher_screen.c — dependency-free SDL2 launcher screen for the native port.
 *
 * Renders a 640x480 virtual UI with an embedded 5x7 bitmap font, supports
 * keyboard, mouse, and gamepad navigation, and provides a menu skeleton for
 * options (display mode, window scale, aspect ratio, and texture filter).
 */

#include "snesrecomp/launcher_screen.h"
#include "snesrecomp/platform.h"
#include "snesrecomp/savestate.h"
#include "snesrecomp/rom_data.h"
#include "snesrecomp/menu_overlay.h"
#include "snesrecomp/input.h"
#include "snesrecomp/version_update.h"
#include "launcher_font.h"
#include "stb_image.h"

#include <SDL.h>
#include <stdint.h>
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define VIRTUAL_W 640
#define VIRTUAL_H 480
#define MAX_HITS  64
#define BIND_BTN_COUNT 12
#define EXTRACT_FILE_MAX 512
#define EXTRACT_VISIBLE 9
#define EXTRACT_ROW_H 24
#define EXTRACT_ROW_GAP 2
#define SHADER_FILE_MAX 32
#define SHADER_DROPDOWN_VISIBLE 4
#define OPT_ROW_H 15
#define OPT_ROW_GAP 0
#define OPT_ROW_Y0 128

typedef enum LauncherPage {
    LP_MAIN = 0,
    LP_OPTIONS,
    LP_CONTROLS,
    LP_ABOUT,
    LP_SAVE,
    LP_LOAD,
    LP_EXTRACT
} LauncherPage;

typedef enum MainAction {
    MA_CONTINUE = 0,
    MA_START,
    MA_SAVE,
    MA_LOAD,
    MA_EXTRACT,
    MA_OPTIONS,
    MA_CONTROLS,
    MA_ABOUT,
    MA_QUIT
} MainAction;

typedef struct Canvas {
    SDL_Window *win;
    SDL_Renderer *ren;
    int out_w, out_h;
    int win_w, win_h;
    float scale, ox, oy;
} Canvas;

typedef enum HitKind {
    HIT_NONE = 0,
    HIT_MAIN,
    HIT_OPTION,
    HIT_SPEED_TIER,
    HIT_SLOT,
    HIT_FILE,
    HIT_BACK,
    HIT_BIND,
    HIT_BIND_RESET,
    HIT_CONFIRM_CANCEL,
    HIT_CONFIRM_OVERWRITE,
    HIT_MUSIC_TOGGLE,
    HIT_SHADER_ITEM,
    HIT_SHARPEN_SLIDER,
    HIT_MUSIC_SLIDER,
    HIT_SOUND_SLIDER,
    HIT_UPDATE_LINK,
    HIT_UPDATE_POPUP_ACTION
} HitKind;

typedef enum OptionRow {
    OPT_DISPLAY = 0,
    OPT_SCALE,
    OPT_ASPECT,
    OPT_INTEGER,
    OPT_FILTER,
    OPT_SPEED,
    OPT_FPS,
    OPT_MOUSE,
    OPT_WIDE,
    OPT_ASSAULT_AUTO,
    OPT_ENHANCED_MUSIC,
    OPT_ENHANCED_SOUND,
    OPT_MUSIC_VOLUME,
    OPT_SOUND_VOLUME,
    OPT_SHADER,
    OPT_HDR,
    OPT_WEATHER,
    OPT_SHARPEN,
    OPT_SHARPEN_LEVEL,
    OPT_BACK
} OptionRow;

typedef struct Hit {
    SDL_Rect rect;
    HitKind kind;
    int id;
} Hit;

typedef struct BrowserEntry {
    char name[128];
    bool is_dir;
} BrowserEntry;

typedef struct Launcher {
    Canvas cv;
    LauncherPage page;
    int main_sel;
    int opt_sel;
    int scale;
    int filter;
    int display_mode;
    int aspect_mode;
    int speed;
    int show_fps;
    int mouse_aim;
    int wide_view;
    int assault_auto;
    int hdr;
    int weather;
    int integer_scale;
    int sharpen;
    int sharpen_level;
    int enhanced_music;
    int enhanced_sound;
    int music_volume;
    int sound_volume;
    bool sharpen_drag;
    int sharpen_track_x, sharpen_track_y, sharpen_track_w;
    bool music_vol_drag;
    int music_track_x, music_track_y, music_track_w;
    bool sound_vol_drag;
    int sound_track_x, sound_track_y, sound_track_w;
    char shader[PLATFORM_SHADER_NAME_MAX];
    char shader_files[SHADER_FILE_MAX][PLATFORM_SHADER_NAME_MAX];
    int shader_count;
    int shader_sel;          /* 0 = NONE, 1..count = shader_files[idx-1] */
    int shader_menu_scroll;
    bool shader_menu_open;
    int bind_sel_row;
    int bind_sel_col;
    int bind_capture; /* 0 none, 1 keyboard, 2 gamepad */
    int bind_cap_player;
    int bind_cap_btn;
    int bind_after_scancode; /* swallow repeats of the just-bound key */
    bool resume_mode;
    bool rom_extracted;   /* cached extracted_data/ availability at launch */
    bool done;
    bool start;
    LauncherLiveUpdateFn live_update;
    void *live_user;
    const LauncherSlotOps *slot_ops;
    const LauncherExtractOps *extract_ops;
    int slot_sel;
    bool slot_exists[SNESRECOMP_TOTAL_SAVESTATE_SLOTS];
    char slot_label[SNESRECOMP_TOTAL_SAVESTATE_SLOTS][48];
    bool confirm_overwrite;
    int confirm_slot;
    int confirm_choice; /* 0 = cancel, 1 = overwrite */
    bool music_started;
    bool music_on;
    bool update_hover;
    bool update_popup;
    int update_choice; /* 0 = release page, 1 = update now / close */
    char notice[128];
    char browse_dir[PATH_MAX];
    BrowserEntry files[EXTRACT_FILE_MAX];
    int file_count;
    int file_sel;
    int file_top;
    SDL_Texture *thumb_tex;
    int thumb_slot;
    int thumb_w, thumb_h;
    SDL_Texture *logo_tex;
    int logo_w, logo_h;
    bool logo_tried;
    SDL_GameController *pads[4];
    int npads;
    uint32_t pad_prev[4];
    int hit_count;
    Hit hits[MAX_HITS];
} Launcher;

static SDL_Rect vrect(Canvas *c, int x, int y, int w, int h) {
    SDL_Rect r;
    r.x = (int)(c->ox + (float)x * c->scale + 0.5f);
    r.y = (int)(c->oy + (float)y * c->scale + 0.5f);
    r.w = (int)((float)w * c->scale + 0.5f);
    r.h = (int)((float)h * c->scale + 0.5f);
    if (r.w < 1) r.w = 1;
    if (r.h < 1) r.h = 1;
    return r;
}

static void fill_v(Canvas *c, int x, int y, int w, int h, SDL_Color color) {
    if (w <= 0 || h <= 0) return;
    SDL_SetRenderDrawColor(c->ren, color.r, color.g, color.b, color.a);
    SDL_Rect r = vrect(c, x, y, w, h);
    SDL_RenderFillRect(c->ren, &r);
}

static void frame_v(Canvas *c, int x, int y, int w, int h, int t, SDL_Color color) {
    fill_v(c, x, y, w, t, color);
    fill_v(c, x, y + h - t, w, t, color);
    fill_v(c, x, y, t, h, color);
    fill_v(c, x + w - t, y, t, h, color);
}

static void draw_text(Canvas *c, const char *text, int x, int y, int s,
                      int align, SDL_Color color) {
    if (!text || !*text) return;
    int len = (int)strlen(text);
    int w = len * 6 * s - s;
    if (align == 1) x -= w / 2;
    else if (align == 2) x -= w;
    for (int i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)text[i];
        if (ch >= 'a' && ch <= 'z') ch = (unsigned char)toupper(ch);
        if (ch < 32 || ch > 126) ch = ' ';
        const unsigned char *cols = launcher_font5x7[ch - 32];
        for (int row = 0; row < 7; row++) {
            int c0 = 0;
            while (c0 < 5) {
                if ((cols[c0] >> row) & 1) {
                    int start = c0;
                    while (c0 < 5 && ((cols[c0] >> row) & 1)) c0++;
                    fill_v(c, x + i * 6 * s + start * s, y + row * s,
                           (c0 - start) * s, s, color);
                } else {
                    c0++;
                }
            }
        }
    }
}

static void draw_text_shadow(Canvas *c, const char *text, int x, int y, int s,
                             int align, SDL_Color color, SDL_Color shadow) {
    draw_text(c, text, x + s, y + s, s, align, shadow);
    draw_text(c, text, x, y, s, align, color);
}

static void draw_button(Canvas *c, int x, int y, int w, int h,
                        const char *label, const char *value, bool selected) {
    SDL_Color bg = selected ? (SDL_Color){20, 72, 96, 255}
                            : (SDL_Color){13, 22, 36, 255};
    SDL_Color border = selected ? (SDL_Color){99, 226, 255, 255}
                                : (SDL_Color){39, 61, 88, 255};
    SDL_Color fg = selected ? (SDL_Color){246, 251, 255, 255}
                            : (SDL_Color){194, 211, 230, 255};
    fill_v(c, x, y, w, h, bg);
    frame_v(c, x, y, w, h, selected ? 2 : 1, border);
    if (selected) fill_v(c, x + 4, y + 5, 4, h - 10, (SDL_Color){255, 92, 80, 255});
    int ty = y + (h - 14) / 2;
    if (value && *value) {
        draw_text(c, label, x + 18, ty, 2, 0, fg);
        draw_text(c, value, x + w - 18, ty, 2, 2, fg);
    } else {
        draw_text(c, label, x + w / 2, ty, 2, 1, fg);
    }
}

static void draw_disabled_button(Canvas *c, int x, int y, int w, int h,
                                 const char *label) {
    fill_v(c, x, y, w, h, (SDL_Color){10, 16, 26, 255});
    frame_v(c, x, y, w, h, 1, (SDL_Color){28, 42, 60, 255});
    draw_text(c, label, x + w / 2, y + (h - 14) / 2, 2, 1,
              (SDL_Color){82, 98, 118, 255});
}

static void draw_green_button(Canvas *c, int x, int y, int w, int h,
                              const char *label, bool selected) {
    SDL_Color bg = selected ? (SDL_Color){16, 78, 44, 255}
                            : (SDL_Color){11, 48, 28, 255};
    SDL_Color border = selected ? (SDL_Color){126, 244, 168, 255}
                                : (SDL_Color){56, 170, 96, 255};
    SDL_Color fg = selected ? (SDL_Color){235, 255, 241, 255}
                            : (SDL_Color){170, 240, 190, 255};
    fill_v(c, x, y, w, h, bg);
    frame_v(c, x, y, w, h, selected ? 2 : 1, border);
    if (selected) fill_v(c, x + 4, y + 5, 4, h - 10,
                         (SDL_Color){255, 92, 80, 255});
    draw_text(c, label, x + w / 2, y + (h - 14) / 2, 2, 1, fg);
}

static void draw_backdrop(Canvas *c) {
    for (int y = 0; y < c->out_h; y += 2) {
        float t = c->out_h > 1 ? (float)y / (float)c->out_h : 0.0f;
        Uint8 r = (Uint8)(7 + (int)(17.0f * t));
        Uint8 g = (Uint8)(12 + (int)(4.0f * t));
        Uint8 b = (Uint8)(22 + (int)(20.0f * t));
        SDL_SetRenderDrawColor(c->ren, r, g, b, 255);
        SDL_Rect line = { 0, y, c->out_w, 2 };
        SDL_RenderFillRect(c->ren, &line);
    }
    SDL_Color grid = { 24, 42, 64, 255 };
    for (int x = 0; x <= VIRTUAL_W; x += 40) fill_v(c, x, 0, 1, VIRTUAL_H, grid);
    for (int y = 0; y <= VIRTUAL_H; y += 40) fill_v(c, 0, y, VIRTUAL_W, 1, grid);
    fill_v(c, 0, 0, VIRTUAL_W, 4, (SDL_Color){72, 198, 230, 255});
    fill_v(c, 0, VIRTUAL_H - 4, VIRTUAL_W, 4, (SDL_Color){62, 42, 82, 255});
}

/* Pause overlay: dim the still-visible game frame but do not paint over it with
 * the opaque launcher backdrop. */
static void draw_pause_overlay(Canvas *c) {
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(c->ren, 4, 8, 16, 150);
    SDL_Rect full = { 0, 0, c->out_w, c->out_h };
    SDL_RenderFillRect(c->ren, &full);
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_NONE);
}

static void draw_header(Canvas *c, const char *title, const char *subtitle);
static void add_hit(Launcher *L, int x, int y, int w, int h,
                    HitKind kind, int id);

static const char *kBindBtnNames[BIND_BTN_COUNT] = {
    "B", "Y", "SELECT", "START", "UP", "DOWN",
    "LEFT", "RIGHT", "A", "X", "L", "R"
};

static void suppress_pad_nav(Launcher *L) {
    for (int i = 0; i < 4; i++) L->pad_prev[i] = 0xFFFFFFFFu;
}

static void begin_bind_capture(Launcher *L, int player, int ispad, int btn) {
    if (player < 1 || player > 2 || btn < 0 || btn >= BIND_BTN_COUNT) return;
    L->bind_capture = ispad ? 2 : 1;
    L->bind_cap_player = player;
    L->bind_cap_btn = btn;
    L->bind_after_scancode = 0;
    suppress_pad_nav(L);
}

static void finish_bind_capture(Launcher *L) {
    L->bind_capture = 0;
    suppress_pad_nav(L);
}

static const char *bind_key_name(int player, int btn) {
    int sc = menu_overlay_key_for_button(player, btn);
    const char *name = sc >= 0 ? SDL_GetScancodeName((SDL_Scancode)sc) : NULL;
    return (name && name[0]) ? name : "<UNSET>";
}

static const char *bind_pad_name(int player, int btn) {
    int pb = menu_overlay_pad_button_for_button(player, btn);
    const char *name = pb >= 0
        ? SDL_GameControllerGetStringForButton((SDL_GameControllerButton)pb)
        : NULL;
    return (name && name[0]) ? name : "<UNSET>";
}

static void render_controls(Launcher *L) {
    Canvas *c = &L->cv;
    draw_header(c, "CONTROLS", "KEYBOARD, PAD BINDINGS + MOUSE CONTROLS");
    static const char *cols[2] = { "KEYBOARD", "GAMEPAD" };
    const int col_x[2] = { 215, 375 };
    const int cell_w = 150, row_h = 17, row_y0 = 142;
    for (int cidx = 0; cidx < 2; cidx++)
        draw_text(c, cols[cidx], col_x[cidx] + cell_w / 2, 130, 1, 1,
                  (SDL_Color){99, 226, 255, 255});

    for (int row = 0; row < BIND_BTN_COUNT; row++) {
        int y = row_y0 + row * row_h;
        draw_text(c, kBindBtnNames[row], 200, y + 4, 1, 2,
                  (SDL_Color){203, 217, 231, 255});
        for (int col = 0; col < 2; col++) {
            int ispad = col;
            int x = col_x[col];
            bool sel = (L->bind_sel_row == row && L->bind_sel_col == col);
            bool cap = (L->bind_capture != 0 &&
                        L->bind_cap_player == 1 &&
                        L->bind_cap_btn == row &&
                        L->bind_capture == (ispad ? 2 : 1));
            SDL_Color bg = sel ? (SDL_Color){20, 72, 96, 255}
                               : (SDL_Color){13, 22, 36, 255};
            SDL_Color border = sel ? (SDL_Color){99, 226, 255, 255}
                                   : (SDL_Color){39, 61, 88, 255};
            SDL_Color fg = sel ? (SDL_Color){246, 251, 255, 255}
                               : (SDL_Color){194, 211, 230, 255};
            fill_v(c, x, y, cell_w, row_h - 1, bg);
            frame_v(c, x, y, cell_w, row_h - 1, sel ? 2 : 1, border);
            const char *txt = cap ? (ispad ? "<PRESS PAD>" : "<PRESS KEY>")
                                  : (ispad ? bind_pad_name(1, row)
                                           : bind_key_name(1, row));
            draw_text(c, txt, x + cell_w / 2, y + 4, 1, 1, fg);
            add_hit(L, x, y, cell_w, row_h - 1, HIT_BIND, row * 2 + col);
        }
    }

    /* Fixed mouse mappings: shown here as a reference (not rebindable). */
    fill_v(c, 100, 348, 440, 1, (SDL_Color){42, 84, 112, 255});
    draw_text(c, "MOUSE CONTROLS", VIRTUAL_W / 2, 353, 1, 1,
              (SDL_Color){99, 226, 255, 255});
    static const char *mouse_labels[4] = {
        "LEFT CLICK", "RIGHT CLICK", "WHEEL (FIELD)", "WHEEL (MENU)"
    };
    static const char *mouse_actions[4] = {
        "CONFIRM / FIRE / USE",
        "BACK / TOGGLE HAND-WEAPON",
        "QUICK CAST SELECTED MAGIC",
        "SCROLL SELECTION UP / DOWN"
    };
    for (int i = 0; i < 4; i++) {
        int y = 366 + i * 12;
        draw_text(c, mouse_labels[i], 305, y, 1, 2,
                  (SDL_Color){203, 217, 231, 255});
        draw_text(c, mouse_actions[i], 320, y, 1, 0,
                  (SDL_Color){225, 236, 247, 255});
    }

    draw_button(c, 100, 414, 220, 28, "RESET DEFAULTS", NULL, false);
    add_hit(L, 100, 414, 220, 28, HIT_BIND_RESET, 1);
    draw_button(c, 340, 414, 200, 28, "BACK", NULL, false);
    add_hit(L, 340, 414, 200, 28, HIT_BACK, 0);
    draw_text(c, L->bind_capture
              ? "PRESS A KEY / PAD BUTTON, OR ESC TO CANCEL"
              : "ARROWS: SELECT   ENTER / CLICK: REBIND   R: RESET DEFAULTS",
              VIRTUAL_W / 2, 452, 1, 1, (SDL_Color){150, 173, 198, 255});
}

static void draw_header(Canvas *c, const char *title, const char *subtitle) {
    SDL_Color shadow = { 21, 82, 102, 255 };
    SDL_Color fg = { 243, 247, 252, 255 };
    SDL_Color dim = { 150, 173, 198, 255 };
    draw_text_shadow(c, title, VIRTUAL_W / 2, 42, 6, 1, fg, shadow);
    draw_text(c, subtitle, VIRTUAL_W / 2, 96, 2, 1, dim);
    fill_v(c, 190, 118, 260, 2, (SDL_Color){66, 185, 214, 255});
    fill_v(c, 210, 122, 220, 1, (SDL_Color){42, 84, 112, 255});
}

static void add_hit(Launcher *L, int x, int y, int w, int h,
                    HitKind kind, int id) {
    if (L->hit_count >= MAX_HITS) return;
    Hit *hit = &L->hits[L->hit_count++];
    hit->rect = vrect(&L->cv, x, y, w, h);
    hit->kind = kind;
    hit->id = id;
}

static int main_item_count(const Launcher *L) {
    (void)L;
    /* Both menus have 8 entries: startup includes Extract ROM; the pause menu
     * includes the most-recent-save loader instead of the startup-only Extract. */
    return 8;
}

static MainAction main_action_at(const Launcher *L, int i) {
    static const MainAction resume[] = {
        MA_START, MA_CONTINUE, MA_SAVE, MA_LOAD, MA_OPTIONS,
        MA_CONTROLS, MA_ABOUT, MA_QUIT
    };
    static const MainAction start[] = {
        MA_CONTINUE, MA_START, MA_LOAD, MA_OPTIONS,
        MA_CONTROLS, MA_ABOUT, MA_EXTRACT, MA_QUIT
    };
    return L->resume_mode ? resume[i] : start[i];
}

static bool main_item_disabled(const Launcher *L, int i) {
    MainAction action = main_action_at(L, i);
    /* ROM extraction is only available on the standalone startup launcher;
     * the pause menu does not include it at all. */
    if (action == MA_EXTRACT && L->resume_mode) return true;
    /* The startup launcher can only enter the game once extracted ROM data
     * with its bank files is present. */
    if (action == MA_START && !L->resume_mode && !L->rom_extracted)
        return true;
    /* Continue / Load Most Recent loads the latest save slot. */
    if (action == MA_CONTINUE) {
        if (!L->resume_mode && !L->rom_extracted) return true;
        if (snesrecomp_savestate_most_recent() < 0) return true;
    }
    return false;
}

static const char *main_disabled_notice(const Launcher *L, int i) {
    MainAction action = main_action_at(L, i);
    if (L->resume_mode && action == MA_EXTRACT)
        return "EXTRACT ROM IS ONLY AVAILABLE AT STARTUP";
    if (!L->resume_mode && action == MA_START)
        return "EXTRACT ROM DATA TO ENABLE START GAME";
    if (action == MA_CONTINUE) {
        if (!L->resume_mode && !L->rom_extracted)
            return "EXTRACT ROM DATA TO ENABLE CONTINUE";
        return L->resume_mode ? "NO SAVES TO LOAD" : "NO SAVES TO CONTINUE";
    }
    return "UNAVAILABLE";
}

static const char *main_label_at(const Launcher *L, int i) {
    static const char *resume[] = {
        "RESUME GAME", "LOAD MOST RECENT", "SAVE GAME", "LOAD GAME",
        "OPTIONS", "CONTROLS", "ABOUT", "QUIT"
    };
    static const char *start[] = {
        "CONTINUE", "START GAME", "LOAD GAME", "OPTIONS",
        "CONTROLS", "ABOUT", "ROM EXTRACTED!", "QUIT"
    };
    MainAction action = main_action_at(L, i);
    if (action == MA_EXTRACT)
        return L->rom_extracted ? "ROM EXTRACTED!" : "EXTRACT ROM";
    return L->resume_mode ? resume[i] : start[i];
}

static int main_index_for_action(const Launcher *L, MainAction action) {
    int n = main_item_count(L);
    for (int i = 0; i < n; i++)
        if (main_action_at(L, i) == action && !main_item_disabled(L, i))
            return i;
    return 0;
}

/* ---- Shader selection (shaders/*.glsl) --------------------------------- */

static void shader_format_name(const char *filename, char *out, size_t out_size,
                               int max_chars) {
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (!filename || !filename[0]) return;
    char tmp[PLATFORM_SHADER_NAME_MAX];
    snprintf(tmp, sizeof(tmp), "%s", filename);
    char *slash = strrchr(tmp, '/');
    char *bslash = strrchr(tmp, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) memmove(tmp, slash + 1, strlen(slash + 1) + 1);
    size_t n = strlen(tmp);
    if (n > 5 && (!strcasecmp(tmp + n - 5, ".glsl") ||
                  !strcasecmp(tmp + n - 5, ".frag")))
        tmp[n - 5] = '\0';
    if (n > 6 && !strcasecmp(tmp + n - 6, ".glslp"))
        tmp[n - 6] = '\0';
    for (char *p = tmp; *p; p++) *p = (char)toupper((unsigned char)*p);
    if (max_chars > 0 && (int)strlen(tmp) > max_chars) {
        if (max_chars > 2) {
            tmp[max_chars - 2] = '.';
            tmp[max_chars - 1] = '.';
        }
        tmp[max_chars] = '\0';
    }
    snprintf(out, out_size, "%s", tmp);
}

static const char *shader_index_filename(const Launcher *L, int idx) {
    if (idx <= 0 || idx > L->shader_count) return "";
    return L->shader_files[idx - 1];
}

static void shader_set_selection(Launcher *L, int idx) {
    if (idx < 0) idx = 0;
    if (idx > L->shader_count) idx = L->shader_count;
    L->shader_sel = idx;
    snprintf(L->shader, sizeof(L->shader), "%s", shader_index_filename(L, idx));
}

static void shader_scan(Launcher *L) {
    L->shader_count = platform_shader_list(L->shader_files, SHADER_FILE_MAX);
    if (!L->shader[0] || !strcasecmp(L->shader, "none")) {
        L->shader[0] = '\0';
        L->shader_sel = 0;
    } else {
        int found = 0;
        for (int i = 0; i < L->shader_count; i++) {
            if (!strcasecmp(L->shader_files[i], L->shader)) {
                found = i + 1;
                break;
            }
        }
        if (found) {
            L->shader_sel = found;
            snprintf(L->shader, sizeof(L->shader), "%s",
                     L->shader_files[found - 1]);
        } else {
            L->shader[0] = '\0';
            L->shader_sel = 0;
        }
    }
    if (L->shader_sel < L->shader_menu_scroll)
        L->shader_menu_scroll = L->shader_sel;
}

static int shader_menu_total(const Launcher *L) {
    return L->shader_count + 1;
}

static void shader_menu_fix_scroll(Launcher *L) {
    int total = shader_menu_total(L);
    if (total <= SHADER_DROPDOWN_VISIBLE) {
        L->shader_menu_scroll = 0;
        return;
    }
    if (L->shader_sel < L->shader_menu_scroll)
        L->shader_menu_scroll = L->shader_sel;
    if (L->shader_sel >= L->shader_menu_scroll + SHADER_DROPDOWN_VISIBLE)
        L->shader_menu_scroll = L->shader_sel - SHADER_DROPDOWN_VISIBLE + 1;
    if (L->shader_menu_scroll < 0) L->shader_menu_scroll = 0;
    if (L->shader_menu_scroll > total - SHADER_DROPDOWN_VISIBLE)
        L->shader_menu_scroll = total - SHADER_DROPDOWN_VISIBLE;
}

static void shader_open_menu(Launcher *L) {
    shader_scan(L);
    L->shader_menu_open = true;
    shader_menu_fix_scroll(L);
}

static void shader_close_menu(Launcher *L) {
    L->shader_menu_open = false;
    /* Restore the committed selection (Escape cancels in-menu movement). */
    shader_scan(L);
}

static void shader_commit_selection(Launcher *L, int idx) {
    shader_set_selection(L, idx);
}

static void shader_menu_move(Launcher *L, int delta) {
    int total = shader_menu_total(L);
    if (total <= 0) return;
    int s = L->shader_sel + delta;
    if (s < 0) s = total - 1;
    if (s >= total) s = 0;
    if (s != L->shader_sel) platform_launcher_ui_move_sound();
    L->shader_sel = s;
    shader_menu_fix_scroll(L);
}


/* Save/load menu rows: quick slots 01-03 at the top, then free slots 01-10.
 * slot_sel and all row-indexed arrays use this menu row order, while the
 * save-slot callbacks receive the underlying slot ID (10..12 quick, 0..9
 * free). */
static int slot_for_row(int row) {
    if (row < SNESRECOMP_QUICKSAVE_SLOTS)
        return SNESRECOMP_QUICKSAVE_SLOT_BASE + row;
    return row - SNESRECOMP_QUICKSAVE_SLOTS;
}

static void slot_row_name(int row, char *out, size_t out_size) {
    snesrecomp_savestate_slot_name(slot_for_row(row), out, out_size);
}

static void refresh_slots(Launcher *L) {
    for (int i = 0; i < SNESRECOMP_TOTAL_SAVESTATE_SLOTS; i++) {
        int slot = slot_for_row(i);
        bool exists = false;
        char label[48] = "EMPTY";
        if (L->slot_ops && L->slot_ops->info) {
            L->slot_ops->info(L->slot_ops->user, slot, &exists,
                              label, (int)sizeof(label));
        } else {
            exists = snesrecomp_savestate_slot_exists(slot);
            if (exists)
                snesrecomp_savestate_slot_label(slot, label, sizeof(label));
        }
        L->slot_exists[i] = exists;
        snprintf(L->slot_label[i], sizeof(L->slot_label[i]), "%s", label);
    }
}

static void invalidate_thumb(Launcher *L) {
    if (L->thumb_tex) SDL_DestroyTexture(L->thumb_tex);
    L->thumb_tex = NULL;
    L->thumb_slot = -1;
    L->thumb_w = L->thumb_h = 0;
}

static bool ensure_logo(Launcher *L) {
    if (L->logo_tried) return L->logo_tex != NULL;
    L->logo_tried = true;
    char path[PATH_MAX];
    if (!platform_asset_path("enhanced/Launcher Logo.png", path, sizeof(path)))
        return false;
    int w = 0, h = 0, comp = 0;
    unsigned char *pixels = stbi_load(path, &w, &h, &comp, 4);
    if (!pixels) return false;
    L->logo_tex = SDL_CreateTexture(L->cv.ren, SDL_PIXELFORMAT_ABGR8888,
                                    SDL_TEXTUREACCESS_STATIC, w, h);
    if (L->logo_tex) {
        SDL_SetTextureBlendMode(L->logo_tex, SDL_BLENDMODE_BLEND);
        if (SDL_UpdateTexture(L->logo_tex, NULL, pixels, w * 4) != 0) {
            SDL_DestroyTexture(L->logo_tex);
            L->logo_tex = NULL;
        } else {
            L->logo_w = w;
            L->logo_h = h;
        }
    }
    stbi_image_free(pixels);
    return L->logo_tex != NULL;
}

static void invalidate_logo(Launcher *L) {
    if (L->logo_tex) SDL_DestroyTexture(L->logo_tex);
    L->logo_tex = NULL;
    L->logo_w = L->logo_h = 0;
    L->logo_tried = false;
}

static bool ensure_thumb(Launcher *L, int row) {
    if (L->thumb_slot == row) return L->thumb_tex != NULL;
    invalidate_thumb(L);
    L->thumb_slot = row;
    char path[512];
    snesrecomp_savestate_slot_paths(slot_for_row(row),
                                    NULL, 0, NULL, 0, path, sizeof(path));
    SDL_Surface *surf = SDL_LoadBMP(path);
    if (!surf) return false;
    L->thumb_tex = SDL_CreateTextureFromSurface(L->cv.ren, surf);
    if (L->thumb_tex) {
        L->thumb_w = surf->w;
        L->thumb_h = surf->h;
    }
    SDL_FreeSurface(surf);
    return L->thumb_tex != NULL;
}

static void render_slots(Launcher *L) {
    Canvas *c = &L->cv;
    bool saving = (L->page == LP_SAVE);
    draw_header(c, saving ? "SAVE GAME" : "LOAD GAME",
                saving ? "QUICK 01-03 + SLOTS 01-10 - SELECT TO SAVE"
                       : "QUICK 01-03 + SLOTS 01-10 - SELECT TO LOAD");

    for (int i = 0; i < SNESRECOMP_TOTAL_SAVESTATE_SLOTS; i++) {
        int y = 126 + i * 20;
        bool sel = (L->slot_sel == i);
        char label[24];
        slot_row_name(i, label, sizeof(label));
        draw_button(c, 38, y, 322, 18, label, L->slot_label[i], sel);
        if (sel)
            draw_text(c, ">", 16, y + 2, 2, 0, (SDL_Color){255, 92, 80, 255});
        add_hit(L, 38, y, 322, 18, HIT_SLOT, i);
        if (i == SNESRECOMP_QUICKSAVE_SLOTS - 1)
            fill_v(c, 38, y + 19, 322, 1, (SDL_Color){42, 84, 112, 255});
    }

    const int px = 382, py = 126, pw = 222, ph = 210;
    fill_v(c, px, py, pw, ph, (SDL_Color){9, 16, 27, 255});
    frame_v(c, px, py, pw, ph, 1, (SDL_Color){57, 110, 135, 255});
    if (ensure_thumb(L, L->slot_sel)) {
        int avail_w = pw - 12, avail_h = ph - 12;
        float sx = (float)avail_w / (float)L->thumb_w;
        float sy = (float)avail_h / (float)L->thumb_h;
        float s = sx < sy ? sx : sy;
        int dw = (int)((float)L->thumb_w * s);
        int dh = (int)((float)L->thumb_h * s);
        /* Convert the virtual-coordinate preview rect through the canvas
         * transform, like every other element in the launcher UI. */
        SDL_Rect dst = vrect(c, px + (pw - dw) / 2, py + (ph - dh) / 2, dw, dh);
        SDL_RenderCopy(c->ren, L->thumb_tex, NULL, &dst);
    } else {
        const char *msg = L->slot_exists[L->slot_sel] ? "NO PREVIEW" :
                          (saving ? "EMPTY SLOT" : "NO SAVE DATA");
        draw_text(c, msg, px + pw / 2, py + ph / 2 - 7, 2, 1,
                  (SDL_Color){120, 146, 170, 255});
    }

    char row_name[24];
    slot_row_name(L->slot_sel, row_name, sizeof(row_name));
    char info[96];
    if (L->slot_exists[L->slot_sel])
        snprintf(info, sizeof(info), "%s  %s", row_name,
                 L->slot_label[L->slot_sel]);
    else
        snprintf(info, sizeof(info), "%s  NO SAVE DATA", row_name);
    draw_text(c, info, px + pw / 2, 342, 1, 1, (SDL_Color){150, 173, 198, 255});
    if (L->notice[0])
        draw_text(c, L->notice, VIRTUAL_W / 2, 358, 1, 1,
                  (SDL_Color){255, 190, 90, 255});

    draw_button(c, 200, 390, 240, 28, "BACK", NULL, true);
    add_hit(L, 200, 390, 240, 28, HIT_BACK, 0);
    draw_text(c, saving
              ? "UP / DOWN: SELECT   ENTER / A: SAVE TO SLOT"
              : "UP / DOWN: SELECT   ENTER / A: LOAD SLOT",
              VIRTUAL_W / 2, 425, 1, 1, (SDL_Color){150, 173, 198, 255});
    draw_text(c, "F5: QUICK SAVE (CYCLES 1-2-3)   F9: QUICK LOAD",
              VIRTUAL_W / 2, 439, 1, 1, (SDL_Color){99, 226, 255, 255});
    draw_text(c, "ESC / B: BACK   FILES: SAVESTATES/SLOT_01..10 + QUICK_01..03",
              VIRTUAL_W / 2, 453, 1, 1, (SDL_Color){88, 132, 163, 255});
}

static void render_music_toggle(Launcher *L) {
    if (L->resume_mode || !L->music_started) return;
    Canvas *c = &L->cv;
    const int x = 14, y = 450, w = 104, h = 20;
    bool on = L->music_on;
    SDL_Color bg = on ? (SDL_Color){20, 72, 96, 255}
                      : (SDL_Color){13, 22, 36, 255};
    SDL_Color border = on ? (SDL_Color){99, 226, 255, 255}
                          : (SDL_Color){39, 61, 88, 255};
    SDL_Color fg = on ? (SDL_Color){246, 251, 255, 255}
                      : (SDL_Color){150, 173, 198, 255};
    fill_v(c, x, y, w, h, bg);
    frame_v(c, x, y, w, h, 1, border);
    draw_text(c, on ? "MUSIC ON" : "MUSIC OFF", x + w / 2, y + 6, 1, 1, fg);
    add_hit(L, x, y, w, h, HIT_MUSIC_TOGGLE, 0);
}

static void render_overwrite_confirm(Launcher *L) {
    Canvas *c = &L->cv;
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(c->ren, 2, 6, 12, 190);
    SDL_Rect full = { 0, 0, c->out_w, c->out_h };
    SDL_RenderFillRect(c->ren, &full);
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_NONE);

    const int w = 380, h = 176, x = (VIRTUAL_W - w) / 2, y = 160;
    fill_v(c, x, y, w, h, (SDL_Color){9, 16, 27, 255});
    frame_v(c, x, y, w, h, 2, (SDL_Color){99, 226, 255, 255});
    fill_v(c, x + 2, y + 2, w - 4, 28, (SDL_Color){20, 72, 96, 255});
    draw_text(c, "OVERWRITE SAVE?", VIRTUAL_W / 2, y + 10, 2, 1,
              (SDL_Color){246, 251, 255, 255});
    char line[96];
    char row_name[24];
    slot_row_name(L->confirm_slot, row_name, sizeof(row_name));
    snprintf(line, sizeof(line), "%s ALREADY CONTAINS A SAVE.", row_name);
    draw_text(c, line, VIRTUAL_W / 2, y + 56, 1, 1,
              (SDL_Color){225, 236, 247, 255});
    draw_text(c, "OVERWRITING WILL REPLACE THE EXISTING DATA.",
              VIRTUAL_W / 2, y + 74, 1, 1, (SDL_Color){255, 190, 90, 255});

    /* Only the modal buttons are clickable while the confirmation is open. */
    L->hit_count = 0;
    const int bw = 140, bh = 32, by = y + h - 54;
    draw_button(c, x + 30, by, bw, bh, "CANCEL", NULL,
                L->confirm_choice == 0);
    add_hit(L, x + 30, by, bw, bh, HIT_CONFIRM_CANCEL, 0);
    draw_button(c, x + w - 30 - bw, by, bw, bh, "OVERWRITE", NULL,
                L->confirm_choice == 1);
    add_hit(L, x + w - 30 - bw, by, bw, bh, HIT_CONFIRM_OVERWRITE, 1);
    draw_text(c, "LEFT / RIGHT: SELECT   ENTER / A: CONFIRM   ESC / B: CANCEL",
              VIRTUAL_W / 2, y + h - 14, 1, 1, (SDL_Color){150, 173, 198, 255});
}

static void render_update_popup(Launcher *L) {
    Canvas *c = &L->cv;
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(c->ren, 2, 6, 12, 190);
    SDL_Rect full = { 0, 0, c->out_w, c->out_h };
    SDL_RenderFillRect(c->ren, &full);
    SDL_SetRenderDrawBlendMode(c->ren, SDL_BLENDMODE_NONE);

    const int w = 440, h = 190, x = (VIRTUAL_W - w) / 2, y = 145;
    fill_v(c, x, y, w, h, (SDL_Color){9, 16, 27, 255});
    frame_v(c, x, y, w, h, 2, (SDL_Color){99, 226, 255, 255});
    fill_v(c, x + 2, y + 2, w - 4, 28, (SDL_Color){20, 72, 96, 255});

    VersionUpdateInstallState st = version_update_install_state();
    char latest[48], url[256];
    version_update_get(latest, sizeof(latest), url, sizeof(url));
    L->hit_count = 0;

    if (st == VERSION_UPDATE_INSTALL_RUNNING ||
        st == VERSION_UPDATE_INSTALL_READY) {
        draw_text(c, "UPDATING...", VIRTUAL_W / 2, y + 10, 2, 1,
                  (SDL_Color){246, 251, 255, 255});
        char status[192];
        if (!version_update_install_status(status, sizeof(status)) ||
            !status[0])
            snprintf(status, sizeof(status), "PLEASE WAIT...");
        draw_text(c, status, VIRTUAL_W / 2, y + 62, 1, 1,
                  (SDL_Color){225, 236, 247, 255});
        draw_text(c, "THE GAME WILL RESTART WHEN THE UPDATE IS READY.",
                  VIRTUAL_W / 2, y + 86, 1, 1,
                  (SDL_Color){150, 173, 198, 255});
        draw_text(c, "SAVES AND SETTINGS ARE KEPT.",
                  VIRTUAL_W / 2, y + 104, 1, 1,
                  (SDL_Color){99, 226, 255, 255});
        draw_text(c, "PLEASE WAIT...", VIRTUAL_W / 2, y + h - 18, 1, 1,
                  (SDL_Color){88, 132, 163, 255});
        return;
    }

    if (st == VERSION_UPDATE_INSTALL_FAILED) {
        draw_text(c, "UPDATE FAILED", VIRTUAL_W / 2, y + 10, 2, 1,
                  (SDL_Color){255, 190, 90, 255});
        char status[192];
        if (!version_update_install_status(status, sizeof(status)) ||
            !status[0])
            snprintf(status, sizeof(status),
                     "THE UPDATE COULD NOT BE INSTALLED.");
        draw_text(c, status, VIRTUAL_W / 2, y + 58, 1, 1,
                  (SDL_Color){225, 236, 247, 255});
        draw_text(c, "YOU CAN STILL DOWNLOAD IT FROM THE RELEASE PAGE.",
                  VIRTUAL_W / 2, y + 78, 1, 1,
                  (SDL_Color){150, 173, 198, 255});
        const int bw = 170, bh = 32, by = y + h - 54;
        draw_button(c, x + 30, by, bw, bh, "RELEASE PAGE", NULL,
                    L->update_choice == 0);
        add_hit(L, x + 30, by, bw, bh, HIT_UPDATE_POPUP_ACTION, 0);
        draw_button(c, x + w - 30 - bw, by, bw, bh, "CLOSE", NULL,
                    L->update_choice == 1);
        add_hit(L, x + w - 30 - bw, by, bw, bh, HIT_UPDATE_POPUP_ACTION, 1);
        draw_text(c, "LEFT / RIGHT: SELECT   ENTER / A: CONFIRM   ESC / B: CLOSE",
                  VIRTUAL_W / 2, y + h - 14, 1, 1,
                  (SDL_Color){150, 173, 198, 255});
        return;
    }

    draw_text(c, "UPDATE AVAILABLE", VIRTUAL_W / 2, y + 10, 2, 1,
              (SDL_Color){246, 251, 255, 255});
    char line[96];
    if (latest[0])
        snprintf(line, sizeof(line), "VERSION %s IS AVAILABLE.", latest);
    else
        snprintf(line, sizeof(line), "A NEW VERSION IS AVAILABLE.");
    draw_text(c, line, VIRTUAL_W / 2, y + 54, 1, 1,
              (SDL_Color){225, 236, 247, 255});
    draw_text(c, "GO TO THE RELEASE PAGE OR UPDATE NOW?",
              VIRTUAL_W / 2, y + 74, 1, 1, (SDL_Color){225, 236, 247, 255});
    draw_text(c, "SAVES AND SETTINGS ARE KEPT.",
              VIRTUAL_W / 2, y + 94, 1, 1, (SDL_Color){99, 226, 255, 255});
    const int bw = 170, bh = 32, by = y + h - 54;
    draw_button(c, x + 30, by, bw, bh, "RELEASE PAGE", NULL,
                L->update_choice == 0);
    add_hit(L, x + 30, by, bw, bh, HIT_UPDATE_POPUP_ACTION, 0);
    draw_button(c, x + w - 30 - bw, by, bw, bh, "UPDATE NOW", NULL,
                L->update_choice == 1);
    add_hit(L, x + w - 30 - bw, by, bw, bh, HIT_UPDATE_POPUP_ACTION, 1);
    draw_text(c, "LEFT / RIGHT: SELECT   ENTER / A: CONFIRM   ESC / B: CANCEL",
              VIRTUAL_W / 2, y + h - 14, 1, 1,
              (SDL_Color){150, 173, 198, 255});
}

static int browser_entry_cmp(const void *va, const void *vb) {
    const BrowserEntry *a = (const BrowserEntry *)va;
    const BrowserEntry *b = (const BrowserEntry *)vb;
    if (!strcmp(a->name, "..")) return -1;
    if (!strcmp(b->name, "..")) return 1;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    return strcasecmp(a->name, b->name);
}

static bool browser_set_dir(Launcher *L, const char *dir) {
    if (!dir || !*dir) dir = ".";
    if (strlen(dir) >= sizeof(L->browse_dir)) return false;
    snprintf(L->browse_dir, sizeof(L->browse_dir), "%s", dir);
    L->file_count = 0;
    L->file_sel = 0;
    L->file_top = 0;

    DIR *d = opendir(L->browse_dir);
    if (!d) return false;
    if (strcmp(L->browse_dir, "/") != 0 && L->file_count < EXTRACT_FILE_MAX) {
        BrowserEntry *e = &L->files[L->file_count++];
        snprintf(e->name, sizeof(e->name), "..");
        e->is_dir = true;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL && L->file_count < EXTRACT_FILE_MAX) {
        const char *name = de->d_name;
        if (name[0] == '.') continue;  /* ., .., hidden files */
        char full[PATH_MAX * 2];
        int n = snprintf(full, sizeof(full), "%s/%s", L->browse_dir, name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (stat(full, &st) != 0) continue;
        if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) continue;
        BrowserEntry *e = &L->files[L->file_count++];
        snprintf(e->name, sizeof(e->name), "%s", name);
        e->is_dir = S_ISDIR(st.st_mode);
    }
    closedir(d);
    qsort(L->files, (size_t)L->file_count, sizeof(BrowserEntry), browser_entry_cmp);
    return true;
}

static void browser_go_parent(Launcher *L) {
    if (!strcmp(L->browse_dir, "/")) return;
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", L->browse_dir);
    char *slash = strrchr(parent, '/');
    if (!slash) {
        snprintf(parent, sizeof(parent), ".");
    } else if (slash == parent) {
        parent[1] = '\0';
    } else {
        *slash = '\0';
    }
    L->notice[0] = '\0';
    if (!browser_set_dir(L, parent))
        snprintf(L->notice, sizeof(L->notice), "Cannot open parent directory");
}

static void browser_enter_dir(Launcher *L, const char *name) {
    if (!strcmp(name, "..")) {
        browser_go_parent(L);
        return;
    }
    char path[PATH_MAX * 2];
    int n = snprintf(path, sizeof(path), "%s/%s", L->browse_dir, name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        snprintf(L->notice, sizeof(L->notice), "Path is too long");
        return;
    }
    L->notice[0] = '\0';
    if (!browser_set_dir(L, path))
        snprintf(L->notice, sizeof(L->notice), "Cannot open directory");
}

static void browser_fix_scroll(Launcher *L) {
    if (L->file_sel < L->file_top)
        L->file_top = L->file_sel;
    if (L->file_sel >= L->file_top + EXTRACT_VISIBLE)
        L->file_top = L->file_sel - EXTRACT_VISIBLE + 1;
    if (L->file_top < 0) L->file_top = 0;
    if (L->file_top > L->file_count - EXTRACT_VISIBLE)
        L->file_top = L->file_count - EXTRACT_VISIBLE;
    if (L->file_top < 0) L->file_top = 0;
}

static void extract_path(Launcher *L, const char *path) {
    if (!L->extract_ops || !L->extract_ops->extract) {
        snprintf(L->notice, sizeof(L->notice), "Extraction is unavailable");
        return;
    }
    char message[128] = {0};
    bool ok = L->extract_ops->extract(L->extract_ops->user, path,
                                      message, sizeof(message));
    /* Refresh the cached startup status after an extraction attempt so the
     * main-menu Extract button turns green immediately when data is present. */
    L->rom_extracted = snesrecomp_extracted_data_available();
    if (message[0])
        snprintf(L->notice, sizeof(L->notice), "%s", message);
    else
        snprintf(L->notice, sizeof(L->notice), "%s",
                 ok ? "Extraction complete" : "Extraction failed");
}

static void browser_activate_selected(Launcher *L) {
    if (L->file_sel < 0 || L->file_sel >= L->file_count) return;
    const BrowserEntry *e = &L->files[L->file_sel];
    if (e->is_dir) {
        browser_enter_dir(L, e->name);
        return;
    }
    char path[PATH_MAX * 2];
    int n = snprintf(path, sizeof(path), "%s/%s", L->browse_dir, e->name);
    if (n <= 0 || (size_t)n >= sizeof(path)) {
        snprintf(L->notice, sizeof(L->notice), "Path is too long");
        return;
    }
    extract_path(L, path);
}

static void open_extract_page(Launcher *L) {
    L->page = LP_EXTRACT;
    L->notice[0] = '\0';
    const char *start = getenv("SMK_EXTRACT_DIR");
    char cwd[PATH_MAX];
    if (!start || !*start) {
        if (!getcwd(cwd, sizeof(cwd))) snprintf(cwd, sizeof(cwd), ".");
        start = cwd;
    }
    if (!browser_set_dir(L, start)) {
        snprintf(L->browse_dir, sizeof(L->browse_dir), ".");
        L->file_count = 0;
        L->file_sel = L->file_top = 0;
        snprintf(L->notice, sizeof(L->notice), "Cannot open directory");
    }
}

static void render_extract_browser(Launcher *L) {
    Canvas *c = &L->cv;
    draw_header(c, "EXTRACT ROM DATA", "SELECT A SHADOWRUN (.SFC / .SMC) FILE");
    draw_text(c, "SAVE TARGET: EXTRACTED_DATA/  (BANK FILES + MANIFEST)",
              VIRTUAL_W / 2, 126, 1, 1, (SDL_Color){88, 132, 163, 255});

    char pathbuf[96];
    size_t plen = strlen(L->browse_dir);
    if (plen > 74)
        snprintf(pathbuf, sizeof(pathbuf), "...%s",
                 L->browse_dir + plen - 71);
    else
        snprintf(pathbuf, sizeof(pathbuf), "%s", L->browse_dir);
    draw_text(c, pathbuf, VIRTUAL_W / 2, 138, 1, 1,
              (SDL_Color){150, 173, 198, 255});

    const int x = 100, w = 440, y0 = 150;
    if (L->file_count == 0) {
        draw_text(c, "NO FILES IN THIS DIRECTORY", VIRTUAL_W / 2, 214, 2, 1,
                  (SDL_Color){165, 187, 208, 255});
    }
    for (int row = 0; row < EXTRACT_VISIBLE; row++) {
        int idx = L->file_top + row;
        if (idx >= L->file_count) break;
        int y = y0 + row * (EXTRACT_ROW_H + EXTRACT_ROW_GAP);
        bool sel = (idx == L->file_sel);
        const BrowserEntry *e = &L->files[idx];
        char label[96];
        snprintf(label, sizeof(label), "%s  %s",
                 e->is_dir ? "DIR " : "FILE", e->name);
        if (strlen(label) > 36) {
            label[33] = label[34] = label[35] = '.';
            label[36] = '\0';
        }
        draw_button(c, x, y, w, EXTRACT_ROW_H, label, NULL, sel);
        if (sel)
            draw_text(c, ">", x - 20, y + (EXTRACT_ROW_H - 14) / 2, 2, 0,
                      (SDL_Color){255, 92, 80, 255});
        add_hit(L, x, y, w, EXTRACT_ROW_H, HIT_FILE, idx);
    }

    if (L->notice[0])
        draw_text(c, L->notice, VIRTUAL_W / 2, 388, 1, 1,
                  (SDL_Color){255, 190, 90, 255});
    draw_button(c, 200, 402, 240, 28, "BACK", NULL, true);
    add_hit(L, 200, 402, 240, 28, HIT_BACK, 0);
    draw_text(c, "UP / DOWN: SELECT   ENTER / A: OPEN / EXTRACT",
              VIRTUAL_W / 2, 440, 1, 1, (SDL_Color){150, 173, 198, 255});
    draw_text(c, "LEFT: PARENT   ESC / B: BACK",
              VIRTUAL_W / 2, 458, 1, 1, (SDL_Color){88, 132, 163, 255});
}

static bool render_logo_header(Launcher *L) {
    if (!ensure_logo(L)) return false;
    Canvas *c = &L->cv;
    const int target_w = 280;
    int target_h = (L->logo_h * target_w + L->logo_w / 2) / L->logo_w;
    const int x = (VIRTUAL_W - target_w) / 2;
    const int y = 4;
    SDL_Rect dst = vrect(c, x, y, target_w, target_h);
    SDL_RenderCopy(c->ren, L->logo_tex, NULL, &dst);
    draw_text(c, L->resume_mode ? "PAUSED" : "NATIVE RECOMPILATION",
              VIRTUAL_W / 2, y + target_h + 4, 1, 1,
              (SDL_Color){150, 173, 198, 255});
    fill_v(c, 190, y + target_h + 16, 260, 2,
           (SDL_Color){66, 185, 214, 255});
    fill_v(c, 210, y + target_h + 20, 220, 1,
           (SDL_Color){42, 84, 112, 255});
    return true;
}

static int options_visible_count(const Launcher *L) {
    return 19 + (L->sharpen ? 1 : 0);
}

static OptionRow option_row_at(const Launcher *L, int idx) {
    if (idx <= (int)OPT_SHARPEN) return (OptionRow)idx;
    if (idx == (int)OPT_SHARPEN_LEVEL && L->sharpen) return OPT_SHARPEN_LEVEL;
    return OPT_BACK;
}

static int option_index_of(const Launcher *L, int row) {
    if (row >= 0 && row <= (int)OPT_SHARPEN) return row;
    if (row == (int)OPT_SHARPEN_LEVEL)
        return L->sharpen ? (int)OPT_SHARPEN_LEVEL : -1;
    if (row == (int)OPT_BACK)
        return L->sharpen ? (int)OPT_BACK : (int)OPT_BACK - 1;
    return -1;
}

static int slider_pct_from_vx(int vx, int tx, int tw) {
    if (tw <= 0) return 0;
    int pct = (vx - tx) * 100 / tw;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

static void set_sharpen_from_vx(Launcher *L, int vx) {
    if (L->sharpen_track_w > 0)
        L->sharpen_level = slider_pct_from_vx(vx, L->sharpen_track_x,
                                              L->sharpen_track_w);
}

static void set_music_volume_from_vx(Launcher *L, int vx) {
    if (L->music_track_w > 0)
        L->music_volume = slider_pct_from_vx(vx, L->music_track_x,
                                             L->music_track_w);
}

static void set_sound_volume_from_vx(Launcher *L, int vx) {
    if (L->sound_track_w > 0)
        L->sound_volume = slider_pct_from_vx(vx, L->sound_track_x,
                                             L->sound_track_w);
}

static void draw_slider_option(Canvas *c, int x, int y, int w, int h,
                               const char *label, int value, bool sel,
                               int *track_x, int *track_y, int *track_w) {
    draw_button(c, x, y, w, h, "", NULL, sel);
    SDL_Color fg = sel ? (SDL_Color){246, 251, 255, 255}
                       : (SDL_Color){194, 211, 230, 255};
    draw_text(c, label, x + 18, y + (h - 14) / 2, 2, 0, fg);
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    const int tx = x + 132;
    const int tw = w - 132 - 72;
    const int ty = y + (h - 6) / 2;
    fill_v(c, tx - 1, ty - 1, tw + 2, 8, (SDL_Color){54, 82, 110, 255});
    fill_v(c, tx, ty, tw, 6, (SDL_Color){24, 38, 58, 255});
    int fillw = (tw * value + 50) / 100;
    if (fillw > 0)
        fill_v(c, tx, ty, fillw, 6, (SDL_Color){66, 185, 214, 255});
    int kx = tx + fillw;
    fill_v(c, kx - 2, ty - 2, 4, 10, (SDL_Color){246, 251, 255, 255});
    char pct[8];
    snprintf(pct, sizeof(pct), "%d%%", value);
    draw_text(c, pct, x + w - 18, y + (h - 14) / 2, 2, 2, fg);
    *track_x = tx;
    *track_y = ty;
    *track_w = tw;
    if (sel)
        draw_text(c, ">", x - 22, y + (h - 14) / 2, 2, 0,
                  (SDL_Color){255, 92, 80, 255});
}

static void render_launcher(Launcher *L) {
    Canvas *c = &L->cv;
    if (L->resume_mode) draw_pause_overlay(c);
    else draw_backdrop(c);
    L->hit_count = 0;

    if (L->page == LP_MAIN) {
        bool has_logo = render_logo_header(L);
        if (!has_logo) {
            draw_header(c, "SHADOWRUN",
                        L->resume_mode ? "PAUSED" : "NATIVE RECOMPILATION");
        }
        const int n = main_item_count(L), x = 165, w = 310;
        const int h = has_logo ? 25 : 30;
        const int gap = has_logo ? 3 : 4;
        const int y0 = has_logo ? 164 : 130;
        for (int i = 0; i < n; i++) {
            int y = y0 + i * (h + gap);
            bool disabled = main_item_disabled(L, i);
            bool sel = !disabled && (L->main_sel == i);
            MainAction action = main_action_at(L, i);
            const char *label = main_label_at(L, i);
            if (disabled)
                draw_disabled_button(c, x, y, w, h, label);
            else if (action == MA_EXTRACT && L->rom_extracted)
                draw_green_button(c, x, y, w, h, label, sel);
            else
                draw_button(c, x, y, w, h, label, NULL, sel);
            if (sel)
                draw_text(c, ">", x - 22, y + (h - 14) / 2, 2, 0,
                          (SDL_Color){255, 92, 80, 255});
            add_hit(L, x, y, w, h, HIT_MAIN, i);
        }
        if (L->notice[0]) {
            char text[96];
            snprintf(text, sizeof(text), "%s", L->notice);
            int notice_y = has_logo
                ? y0 + (n - 1) * (h + gap) + h + 10
                : 403;
            draw_text(c, text, VIRTUAL_W / 2, notice_y, 1, 1,
                      (SDL_Color){255, 190, 90, 255});
        }
        draw_text(c, L->resume_mode
                  ? "UP / DOWN: SELECT   ENTER: ACTIVATE   ESC: RESUME"
                  : "UP / DOWN: SELECT   ENTER / SPACE: ACTIVATE",
                  VIRTUAL_W / 2, 414, 1, 1, (SDL_Color){150, 173, 198, 255});
        draw_text(c, "KEYBOARD / MOUSE / GAMEPAD READY", VIRTUAL_W / 2, 434, 1, 1,
                  (SDL_Color){88, 132, 163, 255});
        /* Build version follows the GitHub release tag; when a newer release
         * exists, a clickable "UPDATE AVAILABLE" link opens its release page.
         * A successful check with no newer release shows "UP TO DATE". */
        char build_line[64];
        snprintf(build_line, sizeof(build_line), "NATIVE BUILD %s",
                 version_update_local_version());
        draw_text(c, build_line, VIRTUAL_W - 16, 454, 1, 2,
                  (SDL_Color){88, 132, 163, 255});
        char upd_latest[48], upd_url[256];
        if (version_update_get(upd_latest, sizeof(upd_latest),
                               upd_url, sizeof(upd_url))) {
            char upd[64];
            if (upd_latest[0])
                snprintf(upd, sizeof(upd), "UPDATE AVAILABLE %s", upd_latest);
            else
                snprintf(upd, sizeof(upd), "UPDATE AVAILABLE");
            SDL_Color link = L->update_hover
                ? (SDL_Color){255, 226, 140, 255}
                : (SDL_Color){255, 190, 90, 255};
            draw_text(c, upd, VIRTUAL_W - 16, 440, 1, 2, link);
            int tw = (int)strlen(upd) * 6 - 1;
            if (L->update_hover)
                fill_v(c, VIRTUAL_W - 16 - tw, 448, tw, 1, link);
            add_hit(L, VIRTUAL_W - 16 - tw - 4, 437, tw + 8, 13,
                    HIT_UPDATE_LINK, 0);
        } else if (version_update_is_up_to_date()) {
            draw_text(c, "UP TO DATE", VIRTUAL_W - 16, 440, 1, 2,
                      (SDL_Color){106, 214, 160, 255});
        }
    } else if (L->page == LP_OPTIONS) {
        draw_header(c, "OPTIONS", "GAME SETTINGS");
        static const char *labels[] = {
            "DISPLAY MODE", "WINDOW SCALE", "ASPECT RATIO", "INTEGER SCALE",
            "FILTER", "GAME SPEED", "SHOW FPS", "MOUSE AIM", "WIDE VIEW",
            "ASSAULT AUTO", "ENHANCED MUSIC", "ENHANCED SOUND", "MUSIC VOL",
            "SOUND VOL", "SHADER", "HDR", "WEATHER", "SHARPEN", "STRENGTH",
            "BACK"
        };
        static const char *mode_names[] = { "BORDERLESS", "FULLSCREEN", "WINDOWED" };
        static const char *aspect_names[] = { "8:7 NATIVE", "4:3 TV", "STRETCH" };
        static const char *speed_names[] = { "1X", "2X", "3X" };
        char scale_val[16], filter_val[16], fps_val[8], mouse_val[8];
        char wide_val[8], assault_val[8], hdr_val[8], weather_val[8];
        char integer_val[8];
        char sharpen_val[8], enhanced_val[8], enhanced_sound_val[8];
        char shader_val[32];
        int dm = L->display_mode;
        if (dm < 0 || dm > 2) dm = SNES_DISPLAY_BORDERLESS;
        int am = L->aspect_mode;
        if (am < 0 || am > 2) am = SNES_ASPECT_8_7;
        int speed = L->speed;
        if (speed < 1 || speed > 3) speed = 1;
        snprintf(scale_val, sizeof(scale_val), "%dX", L->scale);
        snprintf(filter_val, sizeof(filter_val), "%s", L->filter ? "LINEAR" : "NEAREST");
        snprintf(fps_val, sizeof(fps_val), "%s", L->show_fps ? "ON" : "OFF");
        snprintf(mouse_val, sizeof(mouse_val), "%s", L->mouse_aim ? "ON" : "OFF");
        snprintf(wide_val, sizeof(wide_val), "%s", L->wide_view ? "ON" : "OFF");
        snprintf(assault_val, sizeof(assault_val), "%s", L->assault_auto ? "ON" : "OFF");
        snprintf(hdr_val, sizeof(hdr_val), "%s", L->hdr ? "ON" : "OFF");
        snprintf(weather_val, sizeof(weather_val), "%s",
                 L->weather ? "ON" : "OFF");
        snprintf(integer_val, sizeof(integer_val), "%s", L->integer_scale ? "ON" : "OFF");
        snprintf(sharpen_val, sizeof(sharpen_val), "%s", L->sharpen ? "ON" : "OFF");
        snprintf(enhanced_val, sizeof(enhanced_val), "%s", L->enhanced_music ? "ON" : "OFF");
        snprintf(enhanced_sound_val, sizeof(enhanced_sound_val), "%s", L->enhanced_sound ? "ON" : "OFF");
        if (L->shader_sel > 0 && L->shader_sel <= L->shader_count)
            shader_format_name(L->shader_files[L->shader_sel - 1], shader_val,
                               sizeof(shader_val), 17);
        else
            snprintf(shader_val, sizeof(shader_val), "NONE");
        const int x = 145, w = 350, h = OPT_ROW_H, gap = OPT_ROW_GAP, y0 = OPT_ROW_Y0;
        int n_opt = options_visible_count(L);
        for (int idx = 0; idx < n_opt; idx++) {
            OptionRow row = option_row_at(L, idx);
            int y = y0 + idx * (h + gap);
            bool sel = (L->opt_sel == (int)row);
            if (row == OPT_SPEED) {
                /* Three directly clickable speed tiers (1X / 2X / 3X). */
                draw_button(c, x, y, w, h, "", NULL, sel);
                SDL_Color fg = sel ? (SDL_Color){246, 251, 255, 255}
                                   : (SDL_Color){194, 211, 230, 255};
                draw_text(c, labels[row], x + 18, y + (h - 14) / 2, 2, 0, fg);
                const int tier_w = 54, tier_gap = 5, tier_h = 15;
                const int tier_x0 = x + w - 16 - (tier_w * 3 + tier_gap * 2);
                for (int t = 0; t < 3; t++) {
                    int bx = tier_x0 + t * (tier_w + tier_gap);
                    int by = y + (h - tier_h) / 2;
                    draw_button(c, bx, by, tier_w, tier_h, speed_names[t],
                                NULL, speed == t + 1);
                    if (!L->shader_menu_open)
                        add_hit(L, bx, by, tier_w, tier_h, HIT_SPEED_TIER, t + 1);
                }
                /* Full-row hit last so the tier buttons above win the click. */
                if (!L->shader_menu_open)
                    add_hit(L, x, y, w, h, HIT_OPTION, (int)row);
                continue;
            }
            if (row == OPT_SHARPEN_LEVEL || row == OPT_MUSIC_VOLUME ||
                row == OPT_SOUND_VOLUME) {
                int value = row == OPT_SHARPEN_LEVEL ? L->sharpen_level :
                            row == OPT_MUSIC_VOLUME ? L->music_volume :
                            L->sound_volume;
                int *tx = row == OPT_SHARPEN_LEVEL ? &L->sharpen_track_x :
                          row == OPT_MUSIC_VOLUME ? &L->music_track_x :
                          &L->sound_track_x;
                int *ty = row == OPT_SHARPEN_LEVEL ? &L->sharpen_track_y :
                          row == OPT_MUSIC_VOLUME ? &L->music_track_y :
                          &L->sound_track_y;
                int *tw = row == OPT_SHARPEN_LEVEL ? &L->sharpen_track_w :
                          row == OPT_MUSIC_VOLUME ? &L->music_track_w :
                          &L->sound_track_w;
                draw_slider_option(c, x, y, w, h, labels[row], value, sel,
                                   tx, ty, tw);
                if (!L->shader_menu_open) {
                    HitKind sk = row == OPT_SHARPEN_LEVEL ? HIT_SHARPEN_SLIDER :
                                 row == OPT_MUSIC_VOLUME ? HIT_MUSIC_SLIDER :
                                 HIT_SOUND_SLIDER;
                    add_hit(L, *tx - 6, y, *tw + 12, h, sk, 0);
                    add_hit(L, x, y, w, h, HIT_OPTION, (int)row);
                }
                continue;
            }
            const char *value = row == OPT_DISPLAY ? mode_names[dm] :
                                row == OPT_SCALE ? scale_val :
                                row == OPT_ASPECT ? aspect_names[am] :
                                row == OPT_INTEGER ? integer_val :
                                row == OPT_FILTER ? filter_val :
                                row == OPT_FPS ? fps_val :
                                row == OPT_MOUSE ? mouse_val :
                                row == OPT_WIDE ? wide_val :
                                row == OPT_ASSAULT_AUTO ? assault_val :
                                row == OPT_ENHANCED_MUSIC ? enhanced_val :
                                row == OPT_ENHANCED_SOUND ? enhanced_sound_val :
                                row == OPT_SHADER ? shader_val :
                                row == OPT_HDR ? hdr_val :
                                row == OPT_WEATHER ? weather_val :
                                row == OPT_SHARPEN ? sharpen_val : NULL;
            draw_button(c, x, y, w, h, labels[row], value, sel);
            if (row == OPT_SHADER)
                draw_text(c, L->shader_menu_open ? "^" : "v",
                          x + w - 8, y + (h - 14) / 2 - 5, 1, 2,
                          (SDL_Color){99, 226, 255, 255});
            if (sel)
                draw_text(c, ">", x - 22, y + (h - 14) / 2, 2, 0,
                          (SDL_Color){255, 92, 80, 255});
            if (!L->shader_menu_open)
                add_hit(L, x, y, w, h, HIT_OPTION, (int)row);
        }
        if (L->shader_menu_open) {
            int total = shader_menu_total(L);
            int visible = total < SHADER_DROPDOWN_VISIBLE ? total
                                                          : SHADER_DROPDOWN_VISIBLE;
            shader_menu_fix_scroll(L);
            int px = x, pw = w;
            int py = y0 + (int)OPT_SHADER * (h + gap) + h + 2;
            bool need_warn = (L->shader_count == 0) ||
                             !platform_shader_available();
            int ph = visible * 23 + 6 + (need_warn ? 12 : 0);
            fill_v(c, px - 4, py - 4, pw + 8, ph + 8,
                   (SDL_Color){6, 12, 24, 255});
            frame_v(c, px - 4, py - 4, pw + 8, ph + 8, 2,
                    (SDL_Color){99, 226, 255, 255});
            for (int r = 0; r < visible; r++) {
                int idx = L->shader_menu_scroll + r;
                if (idx >= total) break;
                char item_label[64];
                if (idx == 0) snprintf(item_label, sizeof(item_label), "NONE");
                else shader_format_name(L->shader_files[idx - 1], item_label,
                                        sizeof(item_label), 27);
                int iy = py + 3 + r * 23;
                bool chosen = (idx == L->shader_sel);
                draw_button(c, px, iy, pw, 21, item_label, NULL, chosen);
                add_hit(L, px, iy, pw, 21, HIT_SHADER_ITEM, idx);
            }
            if (L->shader_count == 0) {
                int ny = py + 3 + visible * 23 + 1;
                draw_text(c, "NO .GLSL FILES IN shaders/", VIRTUAL_W / 2,
                          ny, 1, 1, (SDL_Color){255, 190, 90, 255});
            } else if (!platform_shader_available()) {
                int ny = py + 3 + visible * 23 + 1;
                draw_text(c, "OPENGL RENDERER REQUIRED FOR SHADERS",
                          VIRTUAL_W / 2, ny, 1, 1,
                          (SDL_Color){255, 190, 90, 255});
            }
        }
        if (!L->shader_menu_open) {
            draw_text(c, "UP / DOWN: SELECT   LEFT / RIGHT: CHANGE",
                      VIRTUAL_W / 2, 436, 1, 1,
                      (SDL_Color){150, 173, 198, 255});
            draw_text(c, "ENTER: ACTIVATE / OPEN SHADER LIST   ESC: BACK",
                      VIRTUAL_W / 2, 453, 1, 1,
                      (SDL_Color){88, 132, 163, 255});
            draw_text(c, "F1/F2/F3: 1X/2X/3X   SLIDERS: DRAG OR LEFT / RIGHT",
                      VIRTUAL_W / 2, 470, 1, 1,
                      (SDL_Color){88, 132, 163, 255});
        }
    } else if (L->page == LP_SAVE || L->page == LP_LOAD) {
        render_slots(L);
    } else if (L->page == LP_EXTRACT) {
        render_extract_browser(L);
    } else if (L->page == LP_CONTROLS) {
        render_controls(L);
    } else {
        draw_header(c, "ABOUT", "SHADOWRUN (USA)");
        static const char *lines[] = {
            "SUPER NINTENDO ENTERTAINMENT SYSTEM - 1993",
            "STRICT NATIVE 65816 RECOMPILATION",
            "NO INTERPRETER FALLBACK IN NATIVE MODE",
            "AUDIO: IN-TREE SPC700 / S-DSP CORE",
            "HARDWARE: NATIVE SNES HARDWARE LAYER",
            "",
            "START GAME TO ENTER THE SHADOWRUN"
        };
        int y = 166;
        for (int i = 0; i < (int)(sizeof(lines) / sizeof(lines[0])); i++) {
            if (lines[i][0])
                draw_text(c, lines[i], VIRTUAL_W / 2, y, i == 0 ? 2 : 1, 1,
                          i == 0 ? (SDL_Color){225, 236, 247, 255}
                                 : (SDL_Color){165, 187, 208, 255});
            y += i == 0 ? 30 : 24;
        }
        char about_build[64];
        snprintf(about_build, sizeof(about_build), "NATIVE BUILD %s",
                 version_update_local_version());
        draw_text(c, about_build, VIRTUAL_W / 2, y, 1, 1,
                  (SDL_Color){88, 132, 163, 255});
        int x = 200, w = 240, h = 38, by = 398;
        draw_button(c, x, by, w, h, "BACK", NULL, true);
        add_hit(L, x, by, w, h, HIT_BACK, 0);
        draw_text(c, "ESC / ENTER: BACK", VIRTUAL_W / 2, 450, 1, 1,
                  (SDL_Color){88, 132, 163, 255});
    }
    render_music_toggle(L);
    if (L->confirm_overwrite)
        render_overwrite_confirm(L);
    if (L->update_popup)
        render_update_popup(L);
}

static void change_option(Launcher *L, int dir) {
    switch (L->opt_sel) {
        case OPT_DISPLAY: {
            int m = L->display_mode + dir;
            if (m < 0) m = 2;
            if (m > 2) m = 0;
            L->display_mode = m;
            break;
        }
        case OPT_SCALE: {
            int s = L->scale + dir;
            if (s < 1) s = 6;
            if (s > 6) s = 1;
            L->scale = s;
            break;
        }
        case OPT_ASPECT: {
            int m = L->aspect_mode + dir;
            if (m < 0) m = 2;
            if (m > 2) m = 0;
            L->aspect_mode = m;
            break;
        }
        case OPT_FILTER:
            L->filter = L->filter ? 0 : 1;
            break;
        case OPT_INTEGER:
            L->integer_scale = L->integer_scale ? 0 : 1;
            break;
        case OPT_SPEED: {
            int s = L->speed + dir;
            if (s < 1) s = 3;
            if (s > 3) s = 1;
            L->speed = s;
            break;
        }
        case OPT_FPS:
            L->show_fps = L->show_fps ? 0 : 1;
            break;
        case OPT_MOUSE:
            L->mouse_aim = L->mouse_aim ? 0 : 1;
            break;
        case OPT_WIDE:
            L->wide_view = L->wide_view ? 0 : 1;
            break;
        case OPT_ASSAULT_AUTO:
            L->assault_auto = L->assault_auto ? 0 : 1;
            break;
        case OPT_ENHANCED_MUSIC:
            L->enhanced_music = L->enhanced_music ? 0 : 1;
            break;
        case OPT_ENHANCED_SOUND:
            L->enhanced_sound = L->enhanced_sound ? 0 : 1;
            break;
        case OPT_MUSIC_VOLUME: {
            int vol = L->music_volume + dir * 5;
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            L->music_volume = vol;
            break;
        }
        case OPT_SOUND_VOLUME: {
            int vol = L->sound_volume + dir * 5;
            if (vol < 0) vol = 0;
            if (vol > 100) vol = 100;
            L->sound_volume = vol;
            break;
        }
        case OPT_SHADER: {
            int total = L->shader_count + 1;
            int s = L->shader_sel + dir;
            if (s < 0) s = total - 1;
            if (s >= total) s = 0;
            shader_commit_selection(L, s);
            break;
        }
        case OPT_HDR:
            L->hdr = L->hdr ? 0 : 1;
            break;
        case OPT_WEATHER:
            L->weather = L->weather ? 0 : 1;
            break;
        case OPT_SHARPEN:
            L->sharpen = L->sharpen ? 0 : 1;
            break;
        case OPT_SHARPEN_LEVEL: {
            int level = L->sharpen_level + dir * 5;
            if (level < 0) level = 0;
            if (level > 100) level = 100;
            L->sharpen_level = level;
            break;
        }
        default:
            break;
    }
}

static void toggle_music(Launcher *L) {
    if (!L->music_started) return;
    L->music_on = !L->music_on;
    platform_launcher_music_set_enabled(L->music_on);
}

static void close_overwrite_confirm(Launcher *L) {
    L->confirm_overwrite = false;
    L->confirm_slot = -1;
    L->confirm_choice = 0;
}

static void save_to_slot(Launcher *L, int row) {
    if (row < 0 || row >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS) return;
    if (row < SNESRECOMP_QUICKSAVE_SLOTS) {
        snprintf(L->notice, sizeof(L->notice), "USE F5 FOR QUICK SAVE");
        return;
    }
    bool ok = L->slot_ops && L->slot_ops->save &&
              L->slot_ops->save(L->slot_ops->user, slot_for_row(row));
    if (ok) {
        char row_name[24];
        slot_row_name(row, row_name, sizeof(row_name));
        snprintf(L->notice, sizeof(L->notice), "SAVED TO %s", row_name);
        refresh_slots(L);
        invalidate_thumb(L);
    } else {
        snprintf(L->notice, sizeof(L->notice), "SAVE FAILED");
    }
}

static void request_save_slot(Launcher *L, int row) {
    if (row < 0 || row >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS) return;
    if (row < SNESRECOMP_QUICKSAVE_SLOTS) {
        snprintf(L->notice, sizeof(L->notice), "USE F5 FOR QUICK SAVE");
        return;
    }
    if (L->slot_exists[row]) {
        L->confirm_overwrite = true;
        L->confirm_slot = row;
        L->confirm_choice = 0; /* safest default */
        L->notice[0] = '\0';
        return;
    }
    save_to_slot(L, row);
}

static void accept_overwrite(Launcher *L) {
    int row = L->confirm_slot;
    close_overwrite_confirm(L);
    if (row >= SNESRECOMP_QUICKSAVE_SLOTS &&
        row < SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
        save_to_slot(L, row);
}

static void close_update_popup(Launcher *L) {
    L->update_popup = false;
    L->update_choice = 0;
    version_update_install_reset();
}

static void update_popup_confirm(Launcher *L) {
    VersionUpdateInstallState st = version_update_install_state();
    if (st == VERSION_UPDATE_INSTALL_FAILED) {
        if (L->update_choice == 0) {
            char latest[48], url[256];
            if (version_update_get(latest, sizeof(latest), url, sizeof(url)))
                platform_open_url(url);
        }
        close_update_popup(L);
        return;
    }
    if (L->update_choice == 0) {
        char latest[48], url[256];
        if (version_update_get(latest, sizeof(latest), url, sizeof(url)))
            platform_open_url(url);
        close_update_popup(L);
        return;
    }
    /* Update now: stage the package in the background; the popup switches to
     * progress and the main loop restarts once the updater is ready. */
    version_update_install_start();
}

static void open_slot_page(Launcher *L, LauncherPage page) {
    L->page = page;
    /* Load Game starts at the quick slots; Save Game starts at the first
     * normal slot because quick slots are managed only by F5. */
    L->slot_sel = (page == LP_SAVE) ? SNESRECOMP_QUICKSAVE_SLOTS : 0;
    L->notice[0] = '\0';
    close_overwrite_confirm(L);
    refresh_slots(L);
    invalidate_thumb(L);
}

static void back_to_main(Launcher *L) {
    LauncherPage old = L->page;
    MainAction target = MA_OPTIONS;
    if (old == LP_OPTIONS) target = MA_OPTIONS;
    else if (old == LP_CONTROLS) target = MA_CONTROLS;
    else if (old == LP_ABOUT) target = MA_ABOUT;
    else if (old == LP_SAVE) target = MA_SAVE;
    else if (old == LP_LOAD) target = MA_LOAD;
    else if (old == LP_EXTRACT) target = MA_EXTRACT;
    close_overwrite_confirm(L);
    L->shader_menu_open = false;
    L->sharpen_drag = false;
    L->music_vol_drag = false;
    L->sound_vol_drag = false;
    L->page = LP_MAIN;
    L->main_sel = main_index_for_action(L, target);
    L->notice[0] = '\0';
}

static void continue_game(Launcher *L) {
    int slot = snesrecomp_savestate_most_recent();
    if (slot < 0) {
        snprintf(L->notice, sizeof(L->notice), "%s",
                 L->resume_mode ? "NO SAVES TO LOAD" : "NO SAVES TO CONTINUE");
        return;
    }
    if (L->slot_ops && L->slot_ops->load &&
        L->slot_ops->load(L->slot_ops->user, slot)) {
        L->start = true;
        L->done = true;
    } else {
        snprintf(L->notice, sizeof(L->notice), "%s",
                 L->resume_mode ? "LOAD FAILED" : "CONTINUE FAILED");
    }
}

static void activate(Launcher *L) {
    if (L->page == LP_MAIN) {
        if (main_item_disabled(L, L->main_sel)) {
            snprintf(L->notice, sizeof(L->notice), "%s",
                     main_disabled_notice(L, L->main_sel));
            return;
        }
        switch (main_action_at(L, L->main_sel)) {
            case MA_CONTINUE: continue_game(L); break;
            case MA_START: L->start = true; L->done = true; break;
            case MA_SAVE: open_slot_page(L, LP_SAVE); break;
            case MA_LOAD: open_slot_page(L, LP_LOAD); break;
            case MA_EXTRACT: {
                char picked[PATH_MAX * 2] = {0};
                int result = 0;
                L->notice[0] = '\0';
                if (L->extract_ops && L->extract_ops->pick_file)
                    result = L->extract_ops->pick_file(L->extract_ops->user,
                                                       picked, sizeof(picked));
                if (result > 0) {
                    extract_path(L, picked);
                } else if (result == 0) {
                    snprintf(L->notice, sizeof(L->notice),
                             "SYSTEM FILE BROWSER UNAVAILABLE");
                }
                /* result < 0: cancelled; stay on the main menu. */
                break;
            }
            case MA_OPTIONS:
                L->page = LP_OPTIONS;
                L->opt_sel = 0;
                L->shader_menu_open = false;
                shader_scan(L);
                break;
            case MA_CONTROLS:
                L->page = LP_CONTROLS;
                L->bind_sel_row = 0;
                L->bind_sel_col = 0;
                L->bind_capture = 0;
                break;
            case MA_ABOUT: L->page = LP_ABOUT; break;
            case MA_QUIT: L->start = false; L->done = true; break;
        }
    } else if (L->page == LP_OPTIONS) {
        if (L->opt_sel == OPT_SHADER) shader_open_menu(L);
        else if (L->opt_sel == OPT_MUSIC_VOLUME ||
                 L->opt_sel == OPT_SOUND_VOLUME) {
            /* Slider rows are adjusted with left/right or by dragging. */
        } else if (L->opt_sel >= OPT_DISPLAY && L->opt_sel <= OPT_SHARPEN)
            change_option(L, 1);
        else if (L->opt_sel == OPT_BACK) back_to_main(L);
    } else if (L->page == LP_EXTRACT) {
        browser_activate_selected(L);
    } else if (L->page == LP_SAVE) {
        request_save_slot(L, L->slot_sel);
    } else if (L->page == LP_LOAD) {
        int row = L->slot_sel;
        char row_name[24];
        slot_row_name(row, row_name, sizeof(row_name));
        if (!L->slot_exists[row]) {
            snprintf(L->notice, sizeof(L->notice), "%s IS EMPTY", row_name);
        } else if (L->slot_ops && L->slot_ops->load &&
                   L->slot_ops->load(L->slot_ops->user, slot_for_row(row))) {
            L->start = true;
            L->done = true;
        } else {
            snprintf(L->notice, sizeof(L->notice), "LOAD FAILED");
        }
    } else if (L->page == LP_CONTROLS) {
        begin_bind_capture(L, 1, L->bind_sel_col & 1, L->bind_sel_row);
    } else {
        back_to_main(L);
    }
}

static void move_selection(Launcher *L, int delta) {
    if (L->page == LP_MAIN) {
        int n = main_item_count(L);
        int old = L->main_sel;
        int s = L->main_sel;
        for (int step = 0; step < n; step++) {
            s += delta;
            if (s < 0) s = n - 1;
            if (s >= n) s = 0;
            if (!main_item_disabled(L, s)) {
                L->main_sel = s;
                break;
            }
        }
        if (L->main_sel != old) platform_launcher_ui_move_sound();
        L->notice[0] = '\0';
    } else if (L->page == LP_OPTIONS) {
        int count = options_visible_count(L);
        int cur = option_index_of(L, L->opt_sel);
        if (cur < 0) cur = 0;
        int s = cur + delta;
        if (s < 0) s = count - 1;
        if (s >= count) s = 0;
        int old = L->opt_sel;
        L->opt_sel = (int)option_row_at(L, s);
        if (L->opt_sel != old) platform_launcher_ui_move_sound();
    } else if (L->page == LP_SAVE || L->page == LP_LOAD) {
        int lo = (L->page == LP_SAVE) ? SNESRECOMP_QUICKSAVE_SLOTS : 0;
        if (L->slot_sel < lo || L->slot_sel >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
            L->slot_sel = lo;
        int old = L->slot_sel;
        int s = L->slot_sel + delta;
        if (s < lo) s = SNESRECOMP_TOTAL_SAVESTATE_SLOTS - 1;
        if (s >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS) s = lo;
        L->slot_sel = s;
        if (L->slot_sel != old) platform_launcher_ui_move_sound();
        L->notice[0] = '\0';
    } else if (L->page == LP_EXTRACT) {
        if (L->file_count > 0) {
            int old = L->file_sel;
            int s = L->file_sel + delta;
            if (s < 0) s = L->file_count - 1;
            if (s >= L->file_count) s = 0;
            L->file_sel = s;
            if (L->file_sel != old) platform_launcher_ui_move_sound();
            browser_fix_scroll(L);
            L->notice[0] = '\0';
        }
    } else if (L->page == LP_CONTROLS) {
        int old = L->bind_sel_row;
        L->bind_sel_row = (L->bind_sel_row + delta + BIND_BTN_COUNT) % BIND_BTN_COUNT;
        if (L->bind_sel_row != old) platform_launcher_ui_move_sound();
    }
}

static void mouse_virtual(Launcher *L, int wx, int wy, int *vx, int *vy) {
    Canvas *c = &L->cv;
    if (c->win_w <= 0 || c->win_h <= 0 || c->scale <= 0.001f) {
        *vx = *vy = -1;
        return;
    }
    float ox = (float)wx * (float)c->out_w / (float)c->win_w;
    float oy = (float)wy * (float)c->out_h / (float)c->win_h;
    *vx = (int)((ox - c->ox) / c->scale);
    *vy = (int)((oy - c->oy) / c->scale);
}

static int hit_test(const Launcher *L, int vx, int vy) {
    if (L->cv.scale <= 0.001f) return -1;
    for (int i = 0; i < L->hit_count; i++) {
        SDL_Rect r = L->hits[i].rect;
        int x = (int)((r.x - L->cv.ox) / L->cv.scale);
        int y = (int)((r.y - L->cv.oy) / L->cv.scale);
        int w = (int)((float)r.w / L->cv.scale);
        int h = (int)((float)r.h / L->cv.scale);
        if (vx >= x && vx < x + w && vy >= y && vy < y + h) return i;
    }
    return -1;
}

static void handle_key(Launcher *L, SDL_Keycode sym) {
    if (L->page == LP_CONTROLS) {
        switch (sym) {
            case SDLK_UP: case SDLK_w:
                L->bind_sel_row = (L->bind_sel_row + BIND_BTN_COUNT - 1) % BIND_BTN_COUNT;
                break;
            case SDLK_DOWN: case SDLK_s:
                L->bind_sel_row = (L->bind_sel_row + 1) % BIND_BTN_COUNT;
                break;
            case SDLK_LEFT: case SDLK_a:
                L->bind_sel_col = (L->bind_sel_col + 1) & 1;
                break;
            case SDLK_RIGHT: case SDLK_d:
                L->bind_sel_col = (L->bind_sel_col + 1) & 1;
                break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                begin_bind_capture(L, 1, L->bind_sel_col & 1,
                                   L->bind_sel_row);
                break;
            case SDLK_r:
                menu_overlay_reset_bindings(1);
                menu_overlay_save_bindings();
                break;
            case SDLK_m:
                toggle_music(L);
                break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE:
                back_to_main(L);
                break;
            default:
                break;
        }
        return;
    }
    switch (sym) {
        case SDLK_UP: case SDLK_w:
            move_selection(L, -1);
            break;
        case SDLK_DOWN: case SDLK_s:
            move_selection(L, 1);
            break;
        case SDLK_LEFT: case SDLK_a:
            if (L->page == LP_OPTIONS) change_option(L, -1);
            else if (L->page == LP_EXTRACT) browser_go_parent(L);
            break;
        case SDLK_RIGHT: case SDLK_d:
            if (L->page == LP_OPTIONS) change_option(L, 1);
            else if (L->page == LP_EXTRACT && L->file_sel >= 0 &&
                     L->file_sel < L->file_count &&
                     L->files[L->file_sel].is_dir) {
                browser_enter_dir(L, L->files[L->file_sel].name);
            }
            break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
            activate(L);
            break;
        case SDLK_F1:
            L->speed = 1;
            break;
        case SDLK_F2:
            L->speed = 2;
            break;
        case SDLK_F3:
            L->speed = 3;
            break;
        case SDLK_m:
            toggle_music(L);
            break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE:
            if (L->page == LP_MAIN) {
                if (L->resume_mode) { L->start = true; L->done = true; }
                else { L->start = false; L->done = true; }
            } else {
                back_to_main(L);
            }
            break;
        default:
            break;
    }
}

static void hit_select(Launcher *L, const Hit *hit) {
    switch (hit->kind) {
        case HIT_MAIN:
            if (!main_item_disabled(L, hit->id) && L->main_sel != hit->id) {
                L->main_sel = hit->id;
                platform_launcher_ui_move_sound();
            }
            break;
        case HIT_OPTION:
            if (L->opt_sel != hit->id) {
                L->opt_sel = hit->id;
                platform_launcher_ui_move_sound();
            }
            break;
        case HIT_SPEED_TIER:
            if (L->opt_sel != OPT_SPEED) {
                L->opt_sel = OPT_SPEED;
                platform_launcher_ui_move_sound();
            }
            break;
        case HIT_FILE:
            if (L->page == LP_EXTRACT && hit->id >= 0 &&
                hit->id < L->file_count && L->file_sel != hit->id) {
                L->file_sel = hit->id;
                L->notice[0] = '\0';
                platform_launcher_ui_move_sound();
            }
            break;
        case HIT_SLOT:
            if ((L->page == LP_SAVE || L->page == LP_LOAD) &&
                hit->id >= 0 && hit->id < SNESRECOMP_TOTAL_SAVESTATE_SLOTS &&
                !(L->page == LP_SAVE &&
                  hit->id < SNESRECOMP_QUICKSAVE_SLOTS) &&
                L->slot_sel != hit->id) {
                L->slot_sel = hit->id;
                L->notice[0] = '\0';
                platform_launcher_ui_move_sound();
            }
            break;
        case HIT_BIND:
            if (L->page == LP_CONTROLS && hit->id >= 0 &&
                hit->id < BIND_BTN_COUNT * 2) {
                int row = hit->id / 2;
                int col = hit->id % 2;
                if (L->bind_sel_row != row || L->bind_sel_col != col)
                    platform_launcher_ui_move_sound();
                L->bind_sel_row = row;
                L->bind_sel_col = col;
            }
            break;
        case HIT_CONFIRM_CANCEL:
        case HIT_CONFIRM_OVERWRITE:
        case HIT_MUSIC_TOGGLE:
            break;
        case HIT_SHARPEN_SLIDER:
            if (L->page == LP_OPTIONS && L->sharpen) {
                if (L->opt_sel != OPT_SHARPEN_LEVEL)
                    platform_launcher_ui_move_sound();
                L->opt_sel = OPT_SHARPEN_LEVEL;
            }
            break;
        case HIT_MUSIC_SLIDER:
            if (L->page == LP_OPTIONS) {
                if (L->opt_sel != OPT_MUSIC_VOLUME)
                    platform_launcher_ui_move_sound();
                L->opt_sel = OPT_MUSIC_VOLUME;
            }
            break;
        case HIT_SOUND_SLIDER:
            if (L->page == LP_OPTIONS) {
                if (L->opt_sel != OPT_SOUND_VOLUME)
                    platform_launcher_ui_move_sound();
                L->opt_sel = OPT_SOUND_VOLUME;
            }
            break;
        case HIT_SHADER_ITEM:
            if (L->page == LP_OPTIONS && L->shader_menu_open &&
                hit->id >= 0 && hit->id <= L->shader_count) {
                if (L->shader_sel != hit->id)
                    platform_launcher_ui_move_sound();
                shader_set_selection(L, hit->id);
                shader_menu_fix_scroll(L);
            }
            break;
        default:
            break;
    }
}

static void hit_activate(Launcher *L, const Hit *hit) {
    switch (hit->kind) {
        case HIT_MAIN:
            if (main_item_disabled(L, hit->id)) {
                snprintf(L->notice, sizeof(L->notice), "%s",
                         main_disabled_notice(L, hit->id));
                break;
            }
            L->main_sel = hit->id;
            activate(L);
            break;
        case HIT_OPTION:
            L->opt_sel = hit->id;
            activate(L);
            break;
        case HIT_SPEED_TIER:
            L->opt_sel = OPT_SPEED;
            L->speed = hit->id;
            break;
        case HIT_FILE:
            if (L->page == LP_EXTRACT && hit->id >= 0 &&
                hit->id < L->file_count) {
                L->file_sel = hit->id;
                L->notice[0] = '\0';
                browser_activate_selected(L);
            }
            break;
        case HIT_SLOT:
            if (L->page == LP_SAVE) {
                if (hit->id >= 0 && hit->id < SNESRECOMP_QUICKSAVE_SLOTS) {
                    snprintf(L->notice, sizeof(L->notice),
                             "USE F5 FOR QUICK SAVE");
                    break;
                }
                if (hit->id >= 0 &&
                    hit->id < SNESRECOMP_TOTAL_SAVESTATE_SLOTS) {
                    L->slot_sel = hit->id;
                    L->notice[0] = '\0';
                    activate(L);
                }
            } else if (L->page == LP_LOAD) {
                if (hit->id >= 0 &&
                    hit->id < SNESRECOMP_TOTAL_SAVESTATE_SLOTS) {
                    L->slot_sel = hit->id;
                    L->notice[0] = '\0';
                    activate(L);
                }
            }
            break;
        case HIT_BACK:
            back_to_main(L);
            break;
        case HIT_BIND:
            if (L->page == LP_CONTROLS && hit->id >= 0 &&
                hit->id < BIND_BTN_COUNT * 2) {
                L->bind_sel_row = hit->id / 2;
                L->bind_sel_col = hit->id % 2;
                begin_bind_capture(L, 1, L->bind_sel_col & 1,
                                   L->bind_sel_row);
            }
            break;
        case HIT_BIND_RESET:
            if (L->page == LP_CONTROLS && hit->id == 1) {
                menu_overlay_reset_bindings(1);
                menu_overlay_save_bindings();
            }
            break;
        case HIT_CONFIRM_CANCEL:
            if (L->confirm_overwrite) close_overwrite_confirm(L);
            break;
        case HIT_CONFIRM_OVERWRITE:
            if (L->confirm_overwrite) accept_overwrite(L);
            break;
        case HIT_MUSIC_TOGGLE:
            toggle_music(L);
            break;
        case HIT_SHARPEN_SLIDER:
            if (L->page == LP_OPTIONS && L->sharpen) {
                L->opt_sel = OPT_SHARPEN_LEVEL;
                L->sharpen_drag = true;
            }
            break;
        case HIT_MUSIC_SLIDER:
            if (L->page == LP_OPTIONS) {
                L->opt_sel = OPT_MUSIC_VOLUME;
                L->music_vol_drag = true;
            }
            break;
        case HIT_SOUND_SLIDER:
            if (L->page == LP_OPTIONS) {
                L->opt_sel = OPT_SOUND_VOLUME;
                L->sound_vol_drag = true;
            }
            break;
        case HIT_SHADER_ITEM:
            if (L->page == LP_OPTIONS && L->shader_menu_open &&
                hit->id >= 0 && hit->id <= L->shader_count) {
                shader_set_selection(L, hit->id);
                L->shader_menu_open = false;
            }
            break;
        case HIT_UPDATE_LINK:
            if (L->page == LP_MAIN) {
                L->update_popup = true;
                L->update_choice = 0;
                L->update_hover = false;
                version_update_install_reset();
            }
            break;
        case HIT_UPDATE_POPUP_ACTION:
            if (L->update_popup) {
                L->update_choice = hit->id ? 1 : 0;
                update_popup_confirm(L);
            }
            break;
        default:
            break;
    }
}

static bool handle_update_popup_event(Launcher *L, SDL_Event *ev) {
    if (!L->update_popup) return false;
    VersionUpdateInstallState st = version_update_install_state();
    if (st == VERSION_UPDATE_INSTALL_RUNNING ||
        st == VERSION_UPDATE_INSTALL_READY) {
        /* Progress modal: ignore input while the package is staged. */
        return true;
    }
    if (ev->type == SDL_KEYDOWN) {
        switch (ev->key.keysym.sym) {
            case SDLK_LEFT: case SDLK_UP: case SDLK_a: case SDLK_w:
                L->update_choice = 0;
                break;
            case SDLK_RIGHT: case SDLK_DOWN: case SDLK_d: case SDLK_s:
                L->update_choice = 1;
                break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                update_popup_confirm(L);
                break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE:
                close_update_popup(L);
                break;
            default:
                break;
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_LEFT) {
        int vx, vy;
        mouse_virtual(L, ev->button.x, ev->button.y, &vx, &vy);
        int h = hit_test(L, vx, vy);
        if (h >= 0 && L->hits[h].kind == HIT_UPDATE_POPUP_ACTION)
            hit_activate(L, &L->hits[h]);
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_RIGHT) {
        close_update_popup(L);
    }
    /* The modal owns all input while it is open. */
    return true;
}

static bool handle_overwrite_event(Launcher *L, SDL_Event *ev) {
    if (!L->confirm_overwrite) return false;
    if (ev->type == SDL_KEYDOWN) {
        switch (ev->key.keysym.sym) {
            case SDLK_LEFT: case SDLK_UP: case SDLK_a: case SDLK_w:
                L->confirm_choice = 0;
                break;
            case SDLK_RIGHT: case SDLK_DOWN: case SDLK_d: case SDLK_s:
                L->confirm_choice = 1;
                break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                if (L->confirm_choice) accept_overwrite(L);
                else close_overwrite_confirm(L);
                break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE:
                close_overwrite_confirm(L);
                break;
            default:
                break;
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_LEFT) {
        int vx, vy;
        mouse_virtual(L, ev->button.x, ev->button.y, &vx, &vy);
        int h = hit_test(L, vx, vy);
        if (h >= 0 &&
            (L->hits[h].kind == HIT_CONFIRM_CANCEL ||
             L->hits[h].kind == HIT_CONFIRM_OVERWRITE)) {
            hit_activate(L, &L->hits[h]);
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_RIGHT) {
        close_overwrite_confirm(L);
    }
    /* The modal owns all input while it is open. */
    return true;
}

static bool handle_shader_menu_event(Launcher *L, SDL_Event *ev) {
    if (!L->shader_menu_open) return false;
    if (ev->type == SDL_KEYDOWN) {
        switch (ev->key.keysym.sym) {
            case SDLK_UP: case SDLK_w: case SDLK_LEFT: case SDLK_a:
                shader_menu_move(L, -1);
                break;
            case SDLK_DOWN: case SDLK_s: case SDLK_RIGHT: case SDLK_d:
                shader_menu_move(L, 1);
                break;
            case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                if (L->page == LP_OPTIONS) {
                    shader_commit_selection(L, L->shader_sel);
                    L->shader_menu_open = false;
                } else {
                    shader_close_menu(L);
                }
                break;
            case SDLK_ESCAPE: case SDLK_BACKSPACE:
                shader_close_menu(L);
                break;
            default:
                break;
        }
    } else if (ev->type == SDL_MOUSEMOTION) {
        int vx, vy;
        mouse_virtual(L, ev->motion.x, ev->motion.y, &vx, &vy);
        int h = hit_test(L, vx, vy);
        if (h >= 0 && L->hits[h].kind == HIT_SHADER_ITEM)
            hit_select(L, &L->hits[h]);
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_LEFT) {
        int vx, vy;
        mouse_virtual(L, ev->button.x, ev->button.y, &vx, &vy);
        int h = hit_test(L, vx, vy);
        if (h >= 0 && L->hits[h].kind == HIT_SHADER_ITEM) {
            shader_set_selection(L, L->hits[h].id);
            L->shader_menu_open = false;
        } else {
            shader_close_menu(L);
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
               ev->button.button == SDL_BUTTON_RIGHT) {
        shader_close_menu(L);
    } else if (ev->type == SDL_MOUSEWHEEL) {
        int dy = ev->wheel.y;
        if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
        if (dy > 0) shader_menu_move(L, -1);
        else if (dy < 0) shader_menu_move(L, 1);
    }
    /* The dropdown owns all input while it is open.
     * SDL_QUIT is handled before this modal check in handle_event(). */
    return true;
}

static void handle_event(Launcher *L, SDL_Event *ev) {
    if (ev->type == SDL_KEYUP && L->bind_after_scancode != 0 &&
        ev->key.keysym.scancode == L->bind_after_scancode) {
        L->bind_after_scancode = 0;
        return;
    }
    if (ev->type == SDL_KEYDOWN &&
        L->bind_after_scancode != 0 &&
        ev->key.keysym.scancode == L->bind_after_scancode) {
        /* The key that was just bound is still held: its repeats must not
         * navigate the Controls page or flip keyboard/gamepad columns. */
        if (ev->key.repeat) return;
        L->bind_after_scancode = 0;
    }
    if (ev->type == SDL_QUIT) {
        L->start = false;
        L->done = true;
    } else if (handle_update_popup_event(L, ev)) {
        /* update modal consumed the event */
    } else if (handle_overwrite_event(L, ev)) {
        /* modal consumed the event */
    } else if (handle_shader_menu_event(L, ev)) {
        /* shader dropdown modal consumed the event */
    } else if (L->bind_capture) {
        if (ev->type == SDL_KEYDOWN) {
            if (ev->key.keysym.sym == SDLK_ESCAPE) {
                finish_bind_capture(L);
            } else if (L->bind_capture == 1 && !ev->key.repeat) {
                SDL_Scancode sc = ev->key.keysym.scancode;
                if (sc == SDL_SCANCODE_UNKNOWN)
                    sc = SDL_GetScancodeFromKey(ev->key.keysym.sym);
                if (sc != SDL_SCANCODE_UNKNOWN) {
                    menu_overlay_set_key_for_button(L->bind_cap_player,
                                                    L->bind_cap_btn, sc);
                    menu_overlay_save_bindings();
                    L->bind_after_scancode = sc;
                }
                finish_bind_capture(L);
            }
        } else if (ev->type == SDL_CONTROLLERBUTTONDOWN) {
            if (L->bind_capture == 2) {
                menu_overlay_set_pad_button_for_button(L->bind_cap_player,
                                                       L->bind_cap_btn,
                                                       ev->cbutton.button);
                menu_overlay_save_bindings();
                finish_bind_capture(L);
            }
        } else if (ev->type == SDL_MOUSEBUTTONDOWN &&
                   ev->button.button == SDL_BUTTON_RIGHT) {
            finish_bind_capture(L);
        }
        return;
    } else if (ev->type == SDL_KEYDOWN) {
        SDL_Keycode sym = ev->key.keysym.sym;
        bool repeat_ok = !ev->key.repeat ||
            sym == SDLK_UP || sym == SDLK_DOWN || sym == SDLK_w || sym == SDLK_s ||
            (L->page == LP_OPTIONS &&
             (L->opt_sel == OPT_SHARPEN_LEVEL ||
              L->opt_sel == OPT_MUSIC_VOLUME ||
              L->opt_sel == OPT_SOUND_VOLUME) &&
             (sym == SDLK_LEFT || sym == SDLK_RIGHT ||
              sym == SDLK_a || sym == SDLK_d));
        if (repeat_ok) handle_key(L, sym);
    } else if (ev->type == SDL_MOUSEWHEEL) {
        int dy = ev->wheel.y;
        if (ev->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) dy = -dy;
        if (dy > 0) move_selection(L, -1);
        else if (dy < 0) move_selection(L, 1);
    } else if (ev->type == SDL_MOUSEMOTION) {
        int vx, vy;
        mouse_virtual(L, ev->motion.x, ev->motion.y, &vx, &vy);
        if (L->sharpen_drag) {
            if (ev->motion.state & SDL_BUTTON_LMASK) {
                if (L->page == LP_OPTIONS && L->sharpen)
                    set_sharpen_from_vx(L, vx);
            } else {
                L->sharpen_drag = false;
            }
        } else if (L->music_vol_drag) {
            if (ev->motion.state & SDL_BUTTON_LMASK) {
                if (L->page == LP_OPTIONS)
                    set_music_volume_from_vx(L, vx);
            } else {
                L->music_vol_drag = false;
            }
        } else if (L->sound_vol_drag) {
            if (ev->motion.state & SDL_BUTTON_LMASK) {
                if (L->page == LP_OPTIONS)
                    set_sound_volume_from_vx(L, vx);
            } else {
                L->sound_vol_drag = false;
            }
        } else {
            int h = hit_test(L, vx, vy);
            L->update_hover = (h >= 0 &&
                               L->hits[h].kind == HIT_UPDATE_LINK);
            if (h >= 0) hit_select(L, &L->hits[h]);
        }
    } else if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_LEFT) {
        int vx, vy;
        mouse_virtual(L, ev->button.x, ev->button.y, &vx, &vy);
        int h = hit_test(L, vx, vy);
        if (h >= 0) {
            if (L->hits[h].kind == HIT_SHARPEN_SLIDER) {
                L->opt_sel = OPT_SHARPEN_LEVEL;
                set_sharpen_from_vx(L, vx);
                L->sharpen_drag = true;
            } else if (L->hits[h].kind == HIT_MUSIC_SLIDER) {
                L->opt_sel = OPT_MUSIC_VOLUME;
                set_music_volume_from_vx(L, vx);
                L->music_vol_drag = true;
            } else if (L->hits[h].kind == HIT_SOUND_SLIDER) {
                L->opt_sel = OPT_SOUND_VOLUME;
                set_sound_volume_from_vx(L, vx);
                L->sound_vol_drag = true;
            } else {
                hit_activate(L, &L->hits[h]);
            }
        }
    } else if (ev->type == SDL_MOUSEBUTTONUP && ev->button.button == SDL_BUTTON_LEFT) {
        L->sharpen_drag = false;
        L->music_vol_drag = false;
        L->sound_vol_drag = false;
    } else if (ev->type == SDL_MOUSEBUTTONDOWN && ev->button.button == SDL_BUTTON_RIGHT) {
        L->sharpen_drag = false;
        L->music_vol_drag = false;
        L->sound_vol_drag = false;
        if (L->page != LP_MAIN) {
            back_to_main(L);
        } else if (L->resume_mode) {
            L->start = true;
            L->done = true;
        }
    }
}
static void open_pads(Launcher *L) {
    SDL_GameControllerEventState(SDL_ENABLE);
    for (int i = 0; i < SDL_NumJoysticks() && L->npads < 4; i++) {
        if (!SDL_IsGameController(i)) continue;
        SDL_GameController *gc = SDL_GameControllerOpen(i);
        if (gc) L->pads[L->npads++] = gc;
    }
}

static void close_pads(Launcher *L) {
    for (int i = 0; i < L->npads; i++) SDL_GameControllerClose(L->pads[i]);
    L->npads = 0;
}

static void poll_pads(Launcher *L) {
    if (L->bind_capture) return;
    for (int i = 0; i < L->npads; i++) {
        if (L->bind_capture) return;
        SDL_GameController *gc = L->pads[i];
        uint32_t mask = 0;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY) < -20000) mask |= 1u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN) ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY) > 20000) mask |= 2u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_LEFT) ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX) < -20000) mask |= 4u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) ||
            SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX) > 20000) mask |= 8u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A)) mask |= 16u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B)) mask |= 32u;
        if (SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_START)) mask |= 64u;
        uint32_t newly = mask & ~L->pad_prev[i];
        L->pad_prev[i] = mask;
        if (!newly) continue;
        if (L->update_popup) {
            VersionUpdateInstallState st = version_update_install_state();
            if (st == VERSION_UPDATE_INSTALL_RUNNING ||
                st == VERSION_UPDATE_INSTALL_READY)
                continue;
            if (newly & (1u | 4u)) L->update_choice = 0;
            if (newly & (2u | 8u)) L->update_choice = 1;
            if (newly & 16u) update_popup_confirm(L);
            if (newly & 32u) close_update_popup(L);
            continue;
        }
        if (L->confirm_overwrite) {
            if (newly & (1u | 4u)) L->confirm_choice = 0;
            if (newly & (2u | 8u)) L->confirm_choice = 1;
            if (newly & 16u) {
                if (L->confirm_choice) accept_overwrite(L);
                else close_overwrite_confirm(L);
            }
            if (newly & 32u) close_overwrite_confirm(L);
            continue;
        }
        if (L->shader_menu_open) {
            if (newly & (1u | 4u)) shader_menu_move(L, -1);
            if (newly & (2u | 8u)) shader_menu_move(L, 1);
            if (newly & 16u) {
                if (L->page == LP_OPTIONS) {
                    shader_commit_selection(L, L->shader_sel);
                    L->shader_menu_open = false;
                } else {
                    shader_close_menu(L);
                }
            }
            if (newly & (32u | 64u)) shader_close_menu(L);
            continue;
        }
        if (newly & 1u) {
            if (L->page == LP_CONTROLS)
                L->bind_sel_row = (L->bind_sel_row + BIND_BTN_COUNT - 1) % BIND_BTN_COUNT;
            else
                move_selection(L, -1);
        }
        if (newly & 2u) {
            if (L->page == LP_CONTROLS)
                L->bind_sel_row = (L->bind_sel_row + 1) % BIND_BTN_COUNT;
            else
                move_selection(L, 1);
        }
        if (newly & 4u) {
            if (L->page == LP_OPTIONS) change_option(L, -1);
            else if (L->page == LP_CONTROLS)
                L->bind_sel_col = (L->bind_sel_col + 1) & 1;
            else if (L->page == LP_EXTRACT) browser_go_parent(L);
        }
        if (newly & 8u) {
            if (L->page == LP_OPTIONS) change_option(L, 1);
            else if (L->page == LP_CONTROLS)
                L->bind_sel_col = (L->bind_sel_col + 1) & 1;
            else if (L->page == LP_EXTRACT && L->file_sel >= 0 &&
                     L->file_sel < L->file_count &&
                     L->files[L->file_sel].is_dir) {
                browser_enter_dir(L, L->files[L->file_sel].name);
            }
        }
        if (newly & 16u) activate(L);
        if (newly & 32u) { if (L->page != LP_MAIN) back_to_main(L); }
        if (newly & 64u) {
            if (L->page == LP_MAIN) { L->start = true; L->done = true; }
            else back_to_main(L);
        }
    }
}

LauncherChoice launcher_screen_show(struct SDL_Window *window,
                                    struct SDL_Renderer *renderer,
                                    int *scale, int *filter, int *display_mode,
                                    int *aspect_mode, int *speed, int *show_fps,
                                    int *mouse_aim, int *wide_view,
                                    int *assault_auto,
                                    int *hdr, int *weather, int *integer_scale,
                                    int *sharpen, int *sharpen_level,
                                    int *enhanced_music, int *enhanced_sound,
                                    int *music_volume, int *sound_volume,
                                    char *shader, int shader_size,
                                    bool resume_mode,
                                    LauncherLiveUpdateFn live_update,
                                    void *live_user,
                                    const LauncherSlotOps *slot_ops,
                                    const LauncherExtractOps *extract_ops) {
    Launcher L;
    memset(&L, 0, sizeof(L));
    L.cv.win = window;
    L.cv.ren = renderer;
    L.slot_ops = slot_ops;
    L.extract_ops = extract_ops;
    L.thumb_slot = -1;
    L.scale = (scale && *scale >= 1 && *scale <= 6) ? *scale : 6;
    L.filter = filter ? (*filter != 0) : 0;
    L.display_mode = display_mode ? *display_mode : SNES_DISPLAY_BORDERLESS;
    L.aspect_mode = aspect_mode ? *aspect_mode : SNES_ASPECT_STRETCH;
    if (L.aspect_mode < SNES_ASPECT_8_7 || L.aspect_mode > SNES_ASPECT_STRETCH)
        L.aspect_mode = SNES_ASPECT_STRETCH;
    L.speed = (speed && *speed >= 1 && *speed <= 3) ? *speed : 1;
    L.show_fps = show_fps ? (*show_fps != 0) : 0;
    L.mouse_aim = mouse_aim ? (*mouse_aim != 0) : 1;
    L.wide_view = wide_view ? (*wide_view != 0) : 1;
    L.assault_auto = assault_auto ? (*assault_auto != 0) : 1;
    L.hdr = hdr ? (*hdr != 0) : 0;
    L.weather = weather ? (*weather != 0) : 0;
    L.integer_scale = integer_scale ? (*integer_scale != 0) : 1;
    L.sharpen = sharpen ? (*sharpen != 0) : 0;
    L.sharpen_level = (sharpen_level && *sharpen_level >= 0 &&
                       *sharpen_level <= 100) ? *sharpen_level : 30;
    L.enhanced_music = enhanced_music ? (*enhanced_music != 0) : 1;
    L.enhanced_sound = enhanced_sound ? (*enhanced_sound != 0) : 1;
    L.music_volume = (music_volume && *music_volume >= 0 &&
                      *music_volume <= 100) ? *music_volume : 100;
    L.sound_volume = (sound_volume && *sound_volume >= 0 &&
                      *sound_volume <= 100) ? *sound_volume : 100;
    L.sharpen_drag = false;
    L.sharpen_track_x = 0;
    L.sharpen_track_y = 0;
    L.sharpen_track_w = 0;
    L.music_vol_drag = false;
    L.music_track_x = 0;
    L.music_track_y = 0;
    L.music_track_w = 0;
    L.sound_vol_drag = false;
    L.sound_track_x = 0;
    L.sound_track_y = 0;
    L.sound_track_w = 0;
    if (shader && shader_size > 0) {
        snprintf(L.shader, sizeof(L.shader), "%.*s",
                 shader_size - 1, shader);
        if (!strcasecmp(L.shader, "none")) L.shader[0] = '\0';
    }
    shader_scan(&L);
    L.resume_mode = resume_mode;
    /* One quick startup check; later extraction attempts refresh this cached
     * status instead of probing extracted_data/ every frame. */
    L.rom_extracted = !resume_mode && snesrecomp_extracted_data_available();
    L.live_update = live_update;
    L.live_user = live_user;
    if (L.display_mode < SNES_DISPLAY_BORDERLESS || L.display_mode > SNES_DISPLAY_WINDOWED)
        L.display_mode = SNES_DISPLAY_BORDERLESS;
    L.page = LP_MAIN;
    L.main_sel = 0;
    if (!L.resume_mode) {
        /* Select the first enabled startup entry: CONTINUE when a save and
         * ROM data are available, otherwise START GAME or EXTRACT ROM. */
        int n = main_item_count(&L);
        for (int i = 0; i < n; i++) {
            if (!main_item_disabled(&L, i)) {
                L.main_sel = i;
                break;
            }
        }
    }
    L.opt_sel = 0;
    L.pad_prev[0] = L.pad_prev[1] = L.pad_prev[2] = L.pad_prev[3] = 0;
    open_pads(&L);
    /* Startup-launcher theme only; the in-game pause menu never starts it. */
    if (!resume_mode)
        L.music_started = platform_launcher_music_start("enhanced/Launcher Theme");
    L.music_on = L.music_started;
    /* Check the GitHub release list once, in the background, so the launcher
     * can show the build version and an "Update Available" link. */
    version_update_check_start();
    bool auto_start = getenv("SMK_LAUNCHER_AUTOSTART") != NULL;
    int frames = 0;

    uint64_t freq = SDL_GetPerformanceFrequency();
    uint64_t frame_start = SDL_GetPerformanceCounter();

    while (!L.done) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) handle_event(&L, &ev);
        poll_pads(&L);
        if (L.done) break;
        if (L.update_popup &&
            version_update_install_state() == VERSION_UPDATE_INSTALL_READY) {
            if (version_update_install_restart()) {
                L.start = false;
                L.done = true;
                break;
            }
        }
        if (L.music_started) platform_launcher_music_pump();

        /* Apply live option changes before measuring the window, since display
         * mode/scale changes can resize or fullscreen it. In resume mode the
         * callback also redraws the paused game frame behind the overlay. */
        if (L.live_update)
            L.live_update(L.live_user, L.scale, L.filter, L.display_mode,
                          L.aspect_mode, L.integer_scale, L.wide_view,
                          L.shader, L.hdr, L.weather, L.sharpen,
                          L.sharpen_level, L.enhanced_music, L.enhanced_sound,
                          L.music_volume, L.sound_volume);

        SDL_GetRendererOutputSize(renderer, &L.cv.out_w, &L.cv.out_h);
        SDL_GetWindowSize(window, &L.cv.win_w, &L.cv.win_h);
        if (L.cv.out_w <= 0 || L.cv.out_h <= 0) {
            L.cv.out_w = VIRTUAL_W;
            L.cv.out_h = VIRTUAL_H;
        }
        float sx = (float)L.cv.out_w / (float)VIRTUAL_W;
        float sy = (float)L.cv.out_h / (float)VIRTUAL_H;
        L.cv.scale = sx < sy ? sx : sy;
        L.cv.ox = ((float)L.cv.out_w - (float)VIRTUAL_W * L.cv.scale) * 0.5f;
        L.cv.oy = ((float)L.cv.out_h - (float)VIRTUAL_H * L.cv.scale) * 0.5f;

        if (!L.resume_mode) {
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
        }
        render_launcher(&L);
        SDL_RenderPresent(renderer);

        frames++;
        if (auto_start && frames >= 2) {
            int start_i = main_index_for_action(&L, MA_START);
            if (main_action_at(&L, start_i) == MA_START &&
                !main_item_disabled(&L, start_i)) {
                L.start = true;
                L.done = true;
            }
        }

        if (!L.done) {
            double elapsed = (double)(SDL_GetPerformanceCounter() - frame_start) * 1000.0 / (double)freq;
            if (elapsed < 16.6) SDL_Delay((Uint32)(16.6 - elapsed));
            frame_start = SDL_GetPerformanceCounter();
        }
    }

    if (L.music_started) platform_launcher_music_stop();
    invalidate_thumb(&L);
    invalidate_logo(&L);
    close_pads(&L);
    if (scale) *scale = L.scale;
    if (filter) *filter = L.filter;
    if (display_mode) *display_mode = L.display_mode;
    if (aspect_mode) *aspect_mode = L.aspect_mode;
    if (speed) *speed = L.speed;
    if (show_fps) *show_fps = L.show_fps;
    if (mouse_aim) *mouse_aim = L.mouse_aim;
    if (wide_view) *wide_view = L.wide_view;
    if (assault_auto) *assault_auto = L.assault_auto;
    if (hdr) *hdr = L.hdr;
    if (weather) *weather = L.weather;
    if (integer_scale) *integer_scale = L.integer_scale ? 1 : 0;
    if (sharpen) *sharpen = L.sharpen ? 1 : 0;
    if (sharpen_level) *sharpen_level = L.sharpen_level;
    if (enhanced_music) *enhanced_music = L.enhanced_music ? 1 : 0;
    if (enhanced_sound) *enhanced_sound = L.enhanced_sound ? 1 : 0;
    if (music_volume) *music_volume = L.music_volume;
    if (sound_volume) *sound_volume = L.sound_volume;
    if (shader && shader_size > 0)
        snprintf(shader, (size_t)shader_size, "%s", L.shader);
    return L.start ? LAUNCHER_CHOICE_START : LAUNCHER_CHOICE_QUIT;
}


