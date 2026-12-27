#ifndef SNESRECOMP_PLATFORM_H
#define SNESRECOMP_PLATFORM_H

/*
 * SDL2 platform layer — windowing, rendering, audio output, frame timing.
 *
 * You usually don't call these directly — snesrecomp_init/end_frame
 * handle it for you. But they're here if you need finer control.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* SNES output resolution (native default; max includes Wide View margins) */
#define SNES_RENDER_WIDTH      512
#define SNES_RENDER_MAX_WIDTH  704
#define SNES_RENDER_HEIGHT     478

/* Window display modes. Default is borderless fullscreen. */
typedef enum SnesDisplayMode {
    SNES_DISPLAY_BORDERLESS = 0, /* borderless desktop fullscreen (default) */
    SNES_DISPLAY_FULLSCREEN = 1, /* exclusive fullscreen */
    SNES_DISPLAY_WINDOWED   = 2  /* bordered window */
} SnesDisplayMode;

/* Aspect-ratio handling for the game picture. Default is the SNES's native
 * 8:7 pixel aspect (256x224 pixels -> ~292x224 display), corrected to 4:3 for
 * a CRT TV, or stretched to fill the available area. */
typedef enum SnesAspectMode {
    SNES_ASPECT_8_7     = 0, /* native SNES 8:7 pixel aspect (default) */
    SNES_ASPECT_4_3     = 1, /* 4:3 TV display aspect */
    SNES_ASPECT_STRETCH = 2  /* fill/stretch (no aspect correction) */
} SnesAspectMode;

/*
 * Headless mode (call before platform_init / snesrecomp_init): no window,
 * renderer, audio device or frame pacing. Screenshots (SNESRECOMP_SHOT_FRAMES)
 * come from the PPU framebuffer; record_path, if non-NULL, pipes every frame
 * to ffmpeg (must be on PATH) as an H.264 mp4. snesrecomp_parse_args() wires
 * this to --headless / --record.
 */
void platform_set_headless(const char *record_path);
bool platform_is_headless(void);

/* Initialize SDL2 window + renderer + audio */
bool platform_init(const char *window_title, int scale);

/* Show the startup launcher screen in a normal window (no-op in headless).
 * Blocks until the user chooses Start Game (returns true) or Quit (false). */
bool platform_show_launcher(void);

/* Open an http(s) URL in the system web browser (the launcher's update link).
 * Returns true when the browser launch was handed off. No-op in headless
 * mode. */
bool platform_open_url(const char *url);

/* Resolve the full path of the running executable. Returns out on success,
 * NULL when the platform cannot report it. Used by the launcher's self-update
 * to replace the right binary and restart it. */
const char *platform_executable_path(char *out, size_t out_size);

/* Startup launcher music and asset lookup -------------------------------- */
/* Resolve a project-relative asset under enhanced/ from the working directory
 * or beside the executable. Returns out on success, NULL if not found. */
const char *platform_asset_path(const char *relative, char *out, size_t out_size);

/* Resolve the game directory (repository/package root) for local data such as
 * saves/: the executable's directory when it contains game files, its parent
 * for a build/ executable, otherwise the executable's directory. The caller's
 * working directory is only a fallback when the executable path is unknown. */
const char *platform_game_dir(char *out, size_t out_size);

/* Load/stream a startup-launcher MP3 through the main SDL audio device. The
 * launcher is responsible for calling pump() each frame and stop() on exit;
 * no launcher music plays during the in-game pause menu. */
bool platform_launcher_music_start(const char *path);
void platform_launcher_music_stop(void);
void platform_launcher_music_set_enabled(bool enabled);
bool platform_launcher_music_enabled(void);

/* Short, quiet two-channel UI tick for launcher selection changes. Plays on
 * its own SDL audio device so it stays immediate even when the launcher theme
 * is off or queued audio is buffered. No-op in headless mode. */
void platform_launcher_ui_move_sound(void);

/* Shader folder discovery under the game directory's shaders/ directory.
 * `platform_shader_list` fills up to max entries with filenames: *.glsl and
 * *.frag files in shaders/, plus *.glslp presets under shaders/presets/.
 * Returns the count. `platform_shader_path` resolves a file inside shaders/. */
#define PLATFORM_SHADER_NAME_MAX 64
int platform_shader_list(char names[][PLATFORM_SHADER_NAME_MAX], int max);
const char *platform_shader_path(const char *name, char *out, size_t out_size);
bool platform_shader_available(void);
void platform_launcher_music_pump(void);

/* Apply the selected game display mode to the window. Used after the launcher
 * (or when the launcher is skipped); no-op in headless mode. */
void platform_apply_game_display_mode(void);

/* Present the current framebuffer (512x478 native or 704x478 Wide View, RGBX8888) */
void platform_present_frame(const uint8_t *framebuffer);

/* Queue audio samples (interleaved stereo int16) */
void platform_queue_audio(const int16_t *samples, int sample_count);

/* Internal hooks implemented by the SDL platform: the native APU-port layer
 * asks the filter before a command handshake is delivered (so matched SPC
 * music starts can be replaced by an enhanced MP3 while sound effects stay
 * live), and tells the platform to resync after a save-state load. */
uint16_t platform_game_music_filter(uint8_t cmd, uint16_t param);
void platform_game_music_sync_reset(void);

/* Poll SDL events. Returns false if quit was requested. */
bool platform_poll_events(void);

/* Wait to maintain ~60 Hz frame timing (scaled by platform_get_speed()) */
void platform_frame_sync(void);

/* Game speed multiplier: 1 = normal, 2 = 2X, 3 = 3X. Session-only: starts at
 * 1X and is reset by platform_reset_speed() on game start/restart/load. */
int  platform_get_speed(void);
void platform_set_speed(int speed);
void platform_reset_speed(void);

/* In-game mouse aiming/controls toggle (Options -> Mouse Aim). */
bool platform_mouse_input_enabled(void);

/* Assault Rifle / Assault Cannon automatic-fire toggle
 * (Options -> Assault Auto). */
bool platform_assault_auto_fire_enabled(void);

/* Request a PNG screenshot of the next presented frame (same path as F12).
 * Written to screenshot_NNNN.png in the working directory. */
void platform_request_screenshot(void);

/*
 * Map the host cursor to SNES screen pixels (x: 0..255, y: 0..223), inverting
 * the same crop/scale/menu-bar offset platform_present_frame applies.
 *
 * Returns false when the pointer is outside the rendered game area (over the
 * menu bar, or off-window), in which case *x/*y are untouched.
 *
 * A SNES mouse is a relative device, so a port that just forwards deltas drifts
 * away from the host cursor and can never recover. With this, a game whose
 * cursor position is known can steer toward the host pointer each frame instead.
 */
bool platform_mouse_to_snes(int *x, int *y);

/* Take accumulated vertical mouse-wheel steps since the last call.  Positive
 * values are wheel-up, negative values are wheel-down.  Consumed by the
 * Shadowrun mouse/menu filter to steer in-game menu selections. */
int platform_mouse_wheel_take(void);

/* Number of left/right/middle-button presses received since the last call.
 * Event-driven so quick clicks between frames are not missed. */
int platform_mouse_left_take(void);
int platform_mouse_right_take(void);
int platform_mouse_middle_take(void);

/* Clean shutdown */
void platform_shutdown(void);

#endif /* SNESRECOMP_PLATFORM_H */
