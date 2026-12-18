/*
 * menu_overlay — Dear ImGui menu system for the SMK launcher.
 *
 * Persistent main menu bar (File / Graphics / Sound / Controller / Multiplayer /
 * Help) over the game, modelled on gb-recompiled's menu_gui. Supports keyboard
 * AND gamepad (Xbox-style SDL_GameController) bindings for BOTH players.
 *
 * The C++ implementation (menu_overlay.cpp) exposes this C API so the C SDL
 * platform + input layers can drive it. Disabled automatically in
 * headless/scripted runs (SMK_HEADLESS) so it never adds overhead or
 * intercepts input during automated flows.
 */
#ifndef SNESRECOMP_MENU_OVERLAY_H
#define SNESRECOMP_MENU_OVERLAY_H

#ifdef __cplusplus
extern "C" {
#endif

struct SDL_Window;
struct SDL_Renderer;

/* Lifecycle. init() is a no-op (stays disabled) when SMK_HEADLESS/SMK_SCRIPT is
 * set. All other calls are safe when disabled. */
void menu_overlay_init(struct SDL_Window *window, struct SDL_Renderer *renderer);
void menu_overlay_shutdown(void);
int  menu_overlay_is_enabled(void);

/* Feed an SDL_Event (void* to keep this header SDL-free).
 * Returns 1 if the menu captured the event (game should ignore it). */
int  menu_overlay_process_event(const void *sdl_event);

/* Build + render the menu for this frame (after the game frame is copied to the
 * renderer, before SDL_RenderPresent). */
void menu_overlay_render(struct SDL_Renderer *renderer);

/* 1 while the menu is capturing input — the game must ignore keyboard/pad. */
int  menu_overlay_is_active(void);

/* Height in pixels of the main menu bar (0 when the menu is disabled). The
 * platform renders the game below this so the menu never covers the HUD. */
int  menu_overlay_get_menubar_height(void);

/* Menu-bar background colour (0-255 RGB; 0,0,0 when disabled). The platform
 * clears the frame to this so any strip the bar doesn't paint matches the menu. */
void menu_overlay_get_bar_color(int *r, int *g, int *b);

/* Set by File -> Quit. */
int  menu_overlay_quit_requested(void);

/* One-shot emulator-control requests from the File menu (return 1 once and
 * clear). The host consumes these between frames:
 *   New        -> reset/restart the emulator
 *   Save State -> snesrecomp_save_state()
 *   Load State -> snesrecomp_load_state()
 */
int  menu_overlay_take_reset(void);
int  menu_overlay_take_save_state(void);
int  menu_overlay_take_load_state(void);

/* ---- Settings accessors (polled by the platform each frame) ---- */
int   menu_overlay_get_scale(void);
int   menu_overlay_get_vsync(void);
int   menu_overlay_get_filter(void);      /* 0=nearest, 1=linear */
int   menu_overlay_get_display_mode(void); /* SnesDisplayMode */
int   menu_overlay_get_aspect_mode(void);  /* SnesAspectMode */
int   menu_overlay_get_scanlines(void);
int   menu_overlay_get_show_fps(void);
float menu_overlay_get_volume(void);      /* master 0.0..1.0 (already 0 when muted) */
int   menu_overlay_get_music_volume(void); /* 0..100, or -1 when overlay disabled */
int   menu_overlay_get_sound_volume(void); /* 0..100, or -1 when overlay disabled */
int   menu_overlay_get_enhanced_sound(void); /* 0/1, or -1 when overlay disabled */
void  menu_overlay_set_audio_volumes(int music_percent, int sound_percent);
void  menu_overlay_set_enhanced_sound(int enabled);

/* Sync launcher/pause-menu graphics choices into the overlay's state. */
void  menu_overlay_set_graphics_settings(int scale, int filter,
                                         int display_mode, int aspect_mode);

/* ---- Per-player input bindings (player = 1 or 2) ---- */
/* Keyboard SDL_Scancode bound to a SNES button (SNES_BTN_IDX_*), or -1. */
int menu_overlay_key_for_button(int player, int snes_btn_idx);
/* Gamepad SDL_GameControllerButton bound to a SNES button, or -1. */
int menu_overlay_pad_button_for_button(int player, int snes_btn_idx);
/* Rebinding edits (player = 1/2, button index = SNES_BTN_IDX_*). */
void menu_overlay_set_key_for_button(int player, int snes_btn_idx, int scancode);
void menu_overlay_set_pad_button_for_button(int player, int snes_btn_idx,
                                            int pad_button);
void menu_overlay_reset_bindings(int player); /* 0=both, 1=P1, 2=P2 */
void menu_overlay_save_bindings(void);

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_MENU_OVERLAY_H */
