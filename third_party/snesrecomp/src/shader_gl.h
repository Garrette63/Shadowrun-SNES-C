#ifndef SNESRECOMP_SHADER_GL_H
#define SNESRECOMP_SHADER_GL_H

#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>

/* Single-pass RetroArch-style GLSL CRT shader support for the SDL OpenGL
 * renderer. Shaders are sourced from the game's shaders/ directory and applied
 * only to the emulated game texture; SDL-rendered UI/overlays stay untouched. */
bool shader_gl_init(SDL_Window *window, SDL_Renderer *renderer);
void shader_gl_shutdown(void);
bool shader_gl_available(void);
bool shader_gl_active(void);
bool shader_gl_hdr_enabled(void);
void shader_gl_set_hdr(bool enabled);
bool shader_gl_weather_enabled(void);
void shader_gl_set_weather(bool enabled);
void shader_gl_set_sharpen(bool enabled, int percent);
void shader_gl_set_filter(bool linear);
void shader_gl_clear(void);
bool shader_gl_load(const char *path, char *error, size_t error_size);
bool shader_gl_render(const uint8_t *framebuffer, int fb_width,
                      int active_x, int active_y, int active_w, int active_h,
                      const SDL_Rect *dest, float scroll_x, float scroll_y);

#endif /* SNESRECOMP_SHADER_GL_H */