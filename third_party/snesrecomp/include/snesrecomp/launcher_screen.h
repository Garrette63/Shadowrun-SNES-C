#ifndef SNESRECOMP_LAUNCHER_SCREEN_H
#define SNESRECOMP_LAUNCHER_SCREEN_H

#include <stdbool.h>
#include <stddef.h>

struct SDL_Window;
struct SDL_Renderer;

typedef enum LauncherChoice {
    LAUNCHER_CHOICE_QUIT = 0,
    LAUNCHER_CHOICE_START = 1
} LauncherChoice;

/* Optional callback invoked every launcher frame with the current option
 * values. When resume_mode is true it runs before the overlay UI is drawn, so
 * the host can apply changed settings live and redraw the paused game behind
 * the translucent menu. */
typedef void (*LauncherLiveUpdateFn)(void *user, int scale, int filter,
                                     int display_mode, int aspect_mode,
                                     int integer_scale, int wide_view,
                                     const char *shader, int hdr, int weather,
                                     int sharpen, int sharpen_level,
                                     int enhanced_music, int enhanced_sound,
                                     int music_volume, int sound_volume);

/* Save/load slot callbacks for the pause loader menu. `slot` uses the
 * extended save-slot IDs: 0..9 are the ten free slots, 10..12 are the three
 * cycling quick-save slots. The menu shows quick slots first. `info` fills the
 * row label ("EMPTY" or a timestamp). */
typedef struct LauncherSlotOps {
    void *user;
    bool (*save)(void *user, int slot);
    bool (*load)(void *user, int slot);
    void (*info)(void *user, int slot, bool *exists,
                 char *label, int label_size);
} LauncherSlotOps;

/* Extract selected ROM into the runtime's extracted-data folder.
 * `extract` receives the full path chosen by the native file picker (or the
 * built-in fallback browser) and returns a status message. `pick_file` is
 * optional: return 1 with the selected path in path_out, -1 if the user
 * cancelled, or 0 when no system file dialog is available (the launcher
 * reports that the system picker is unavailable). */
typedef struct LauncherExtractOps {
    void *user;
    bool (*extract)(void *user, const char *rom_path,
                    char *message, size_t message_size);
    int (*pick_file)(void *user, char *path_out, size_t path_out_size);
} LauncherExtractOps;

/* Show the launcher (startup, or in-game pause menu when resume_mode is true)
 * and block until the user resumes/starts the game or quits. `scale`, `filter`,
 * `display_mode` (SnesDisplayMode), `aspect_mode` (SnesAspectMode),
 * `speed` (1/2/3), `show_fps` (0/1), `mouse_aim` (0/1), `wide_view` (0/1),
 * `assault_auto` (0/1), `hdr` (0/1), `weather` (0/1), `integer_scale` (0/1),
 * `sharpen` (0/1), `sharpen_level` (0..100), `enhanced_music` (0/1),
 * `enhanced_sound` (0/1), `music_volume` (0..100) and `sound_volume` (0..100)
 * are updated in place if changed from the Options screen. */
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
                                    const LauncherExtractOps *extract_ops);

#endif
