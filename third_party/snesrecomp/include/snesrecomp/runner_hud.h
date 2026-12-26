#ifndef SNESRECOMP_RUNNER_HUD_H
#define SNESRECOMP_RUNNER_HUD_H

#include <SDL.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Draw the recruited-runner HUD overlay inside the active game picture.
 *
 * Up to five recruited runners are shown in a column along the right edge of
 * the game picture, as square portraits (decoded from the ROM's per-character
 * portrait graphics/palettes) with health and mana bars and a white depleting
 * stay bar under each portrait. Slots re-center automatically as runners join
 * or leave. Once Jake has Magic, his own mana bar is drawn under the health bar
 * and includes a vertical marker at the mana level remaining after the
 * currently equipped spell's cost.
 *
 * `game_dst` is the on-screen rectangle of the active game picture (after the
 * menu bar / aspect / integer scaling); `view_w`/`view_h` are the logical SNES
 * picture dimensions (256x224 native, 352x224 Wide View). Runner state comes
 * from the live WRAM, portraits/palettes from the loaded cartridge ROM.
 * Nothing is drawn when no hired runners are active. Live play only; headless
 * and scripted verification runs never call this. */
void runner_hud_draw(SDL_Renderer *renderer, const SDL_Rect *game_dst,
                     int view_w, int view_h);

/* Drop cached portrait textures (call when shutting the renderer down). */
void runner_hud_shutdown(void);

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_RUNNER_HUD_H */
