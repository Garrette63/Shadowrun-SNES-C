/*
 * shader_gl.c — RetroArch-style GLSL shader support (single-pass .glsl/.frag
 * and multi-pass .glslp presets) for the SDL2 OpenGL renderer. SDL2's public
 * renderer API has no shader hook, so this runs raw-GL passes over the game
 * texture and restores the exact GL state SDL's renderer had before returning
 * (UI, badges and launcher stay untouched).
 */

#include "shader_gl.h"
#include "snesrecomp/log.h"
#include "snesrecomp/platform.h"

#include <SDL.h>
#include <SDL_opengl.h>
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef APIENTRY
#define APIENTRY
#endif

/* Loaded via SDL_GL_GetProcAddress so no explicit -lGL link is required. */
static void   (APIENTRY *p_glViewport)(GLint, GLint, GLsizei, GLsizei);
static void   (APIENTRY *p_glGetIntegerv)(GLenum, GLint *);
static void   (APIENTRY *p_glGetBooleanv)(GLenum, GLboolean *);
static GLboolean (APIENTRY *p_glIsEnabled)(GLenum);
static void   (APIENTRY *p_glEnable)(GLenum);
static void   (APIENTRY *p_glDisable)(GLenum);
static void   (APIENTRY *p_glEnableClientState)(GLenum);
static void   (APIENTRY *p_glDisableClientState)(GLenum);
static void   (APIENTRY *p_glGetVertexAttribiv)(GLuint, GLenum, GLint *);
static void   (APIENTRY *p_glActiveTexture)(GLenum);
static void   (APIENTRY *p_glBindTexture)(GLenum, GLuint);
static void   (APIENTRY *p_glGenTextures)(GLsizei, GLuint *);
static void   (APIENTRY *p_glDeleteTextures)(GLsizei, const GLuint *);
static void   (APIENTRY *p_glTexParameteri)(GLenum, GLenum, GLint);
static void   (APIENTRY *p_glTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei,
                                        GLint, GLenum, GLenum, const void *);
static void   (APIENTRY *p_glTexSubImage2D)(GLenum, GLint, GLint, GLint,
                                           GLsizei, GLsizei, GLenum, GLenum,
                                           const void *);
static void   (APIENTRY *p_glPixelStorei)(GLenum, GLint);
static void   (APIENTRY *p_glDrawArrays)(GLenum, GLint, GLsizei);
static void   (APIENTRY *p_glVertexAttribPointer)(GLuint, GLint, GLenum,
                                                  GLboolean, GLsizei, const void *);
static void   (APIENTRY *p_glEnableVertexAttribArray)(GLuint);
static void   (APIENTRY *p_glDisableVertexAttribArray)(GLuint);
static void   (APIENTRY *p_glBindAttribLocation)(GLuint, GLuint, const GLchar *);
static void   (APIENTRY *p_glBindVertexArray)(GLuint);

static GLuint (APIENTRY *p_glCreateShader)(GLenum);
static void   (APIENTRY *p_glShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
static void   (APIENTRY *p_glCompileShader)(GLuint);
static void   (APIENTRY *p_glGetShaderiv)(GLuint, GLenum, GLint *);
static void   (APIENTRY *p_glGetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
static void   (APIENTRY *p_glDeleteShader)(GLuint);
static GLuint (APIENTRY *p_glCreateProgram)(void);
static void   (APIENTRY *p_glAttachShader)(GLuint, GLuint);
static void   (APIENTRY *p_glLinkProgram)(GLuint);
static void   (APIENTRY *p_glGetProgramiv)(GLuint, GLenum, GLint *);
static void   (APIENTRY *p_glGetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *);
static void   (APIENTRY *p_glUseProgram)(GLuint);
static void   (APIENTRY *p_glDeleteProgram)(GLuint);
static GLint  (APIENTRY *p_glGetUniformLocation)(GLuint, const GLchar *);
static void   (APIENTRY *p_glUniform1i)(GLint, GLint);
static void   (APIENTRY *p_glUniform1f)(GLint, GLfloat);
static void   (APIENTRY *p_glUniform2f)(GLint, GLfloat, GLfloat);
static void   (APIENTRY *p_glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *);

static void   (APIENTRY *p_glGenFramebuffers)(GLsizei, GLuint *);
static void   (APIENTRY *p_glDeleteFramebuffers)(GLsizei, const GLuint *);
static void   (APIENTRY *p_glBindFramebuffer)(GLenum, GLuint);
static void   (APIENTRY *p_glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
static GLenum (APIENTRY *p_glCheckFramebufferStatus)(GLenum);

static void   (APIENTRY *p_glBlendFuncSeparate)(GLenum, GLenum, GLenum, GLenum);
static void   (APIENTRY *p_glBlendEquationSeparate)(GLenum, GLenum);
static void   (APIENTRY *p_glBlendEquation)(GLenum);
static void   (APIENTRY *p_glBindBuffer)(GLenum, GLuint);

static SDL_Window   *s_window = NULL;
static SDL_Renderer *s_renderer = NULL;
static bool s_available = false;
static bool s_active = false;
static bool s_hdr_enabled = false;
static bool s_weather_enabled = false;
static bool s_sharpen_enabled = false;
static int s_sharpen_level = 0;
static bool s_linear_filter = false;

#define MAX_PARAMS   32
#define MAX_NAME     80
#define MAX_PASSES   12
#define MAX_BINDINGS 12
#define MAX_PRESET_KV 256
#define MAX_TEX_UNITS 8
#define SCALE_INPUT    0
#define SCALE_VIEWPORT 1
#define SCALE_ABSOLUTE 2
#define SCALE_ORIGINAL 3

typedef struct ShaderParam {
    char name[MAX_NAME];
    GLfloat value;
    GLint loc;
} ShaderParam;

typedef struct PresetKV {
    char key[MAX_NAME];
    char value[256];
} PresetKV;

typedef struct SamplerBinding {
    int kind;       /* 0 = original source, 1 = output of pass pass_index */
    int pass_index;
    GLint loc;
    GLint texsize_loc;
    GLint insize_loc;
} SamplerBinding;

typedef struct PassProgram {
    GLuint program;
    GLint u_mvp, u_tex, u_outsize, u_texsize, u_insize;
    GLint u_framecount, u_framedir, u_frametime;
    ShaderParam params[MAX_PARAMS];
    int nparams;
    SamplerBinding bindings[MAX_BINDINGS];
    int nbindings;
    int scale_tx, scale_ty;
    double scale_x, scale_y;
    bool linear;
    bool fp_fbo;
    bool scale_explicit;
    char alias[64];
    GLuint fbo, tex;
    int out_w, out_h, in_w, in_h;
} PassProgram;

static PassProgram s_pass[MAX_PASSES];
static int s_npasses = 0;
static GLuint s_blit_program = 0;
static GLint s_blit_tex = -1;
static GLint s_blit_hdr = -1;
static GLint s_blit_weather = -1;
static GLint s_blit_sharpen = -1;
static GLint s_blit_texel = -1;
static GLint s_blit_lamp_pos = -1;
static GLint s_blit_lamp_on = -1;
static GLint s_blit_logical = -1;
static GLint s_blit_time = -1;
static GLint s_blit_scroll = -1;
static GLuint s_src_tex = 0;
static int s_src_w = 0, s_src_h = 0;
static uint8_t *s_convert_buf = NULL;
static size_t s_convert_cap = 0;
static uint32_t s_frame_count = 0;

static void shader_error(char *error, size_t error_size, const char *fmt, ...) {
    if (!error || error_size == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(error, error_size, fmt, ap);
    va_end(ap);
}

static void *gl_load(const char *name) {
    return (void *)SDL_GL_GetProcAddress(name);
}

#define LOAD_GL(fn, type) do { \
    p_##fn = (type)gl_load(#fn); \
    if (!p_##fn) { \
        SR_LOG_WARN("shader: missing GL function %s", #fn); \
        return false; \
    } \
} while (0)

static bool load_gl_functions(void) {
    LOAD_GL(glViewport, void (APIENTRY *)(GLint, GLint, GLsizei, GLsizei));
    LOAD_GL(glGetIntegerv, void (APIENTRY *)(GLenum, GLint *));
    LOAD_GL(glGetBooleanv, void (APIENTRY *)(GLenum, GLboolean *));
    LOAD_GL(glIsEnabled, GLboolean (APIENTRY *)(GLenum));
    LOAD_GL(glEnable, void (APIENTRY *)(GLenum));
    LOAD_GL(glDisable, void (APIENTRY *)(GLenum));
    LOAD_GL(glEnableClientState, void (APIENTRY *)(GLenum));
    LOAD_GL(glDisableClientState, void (APIENTRY *)(GLenum));
    LOAD_GL(glGetVertexAttribiv, void (APIENTRY *)(GLuint, GLenum, GLint *));
    LOAD_GL(glActiveTexture, void (APIENTRY *)(GLenum));
    LOAD_GL(glBindTexture, void (APIENTRY *)(GLenum, GLuint));
    LOAD_GL(glGenTextures, void (APIENTRY *)(GLsizei, GLuint *));
    LOAD_GL(glDeleteTextures, void (APIENTRY *)(GLsizei, const GLuint *));
    LOAD_GL(glTexParameteri, void (APIENTRY *)(GLenum, GLenum, GLint));
    LOAD_GL(glTexImage2D, void (APIENTRY *)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *));
    LOAD_GL(glTexSubImage2D, void (APIENTRY *)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *));
    LOAD_GL(glPixelStorei, void (APIENTRY *)(GLenum, GLint));
    LOAD_GL(glDrawArrays, void (APIENTRY *)(GLenum, GLint, GLsizei));
    LOAD_GL(glVertexAttribPointer, void (APIENTRY *)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *));
    LOAD_GL(glEnableVertexAttribArray, void (APIENTRY *)(GLuint));
    LOAD_GL(glDisableVertexAttribArray, void (APIENTRY *)(GLuint));
    LOAD_GL(glBindAttribLocation, void (APIENTRY *)(GLuint, GLuint, const GLchar *));
    LOAD_GL(glCreateShader, GLuint (APIENTRY *)(GLenum));
    LOAD_GL(glShaderSource, void (APIENTRY *)(GLuint, GLsizei, const GLchar *const *, const GLint *));
    LOAD_GL(glCompileShader, void (APIENTRY *)(GLuint));
    LOAD_GL(glGetShaderiv, void (APIENTRY *)(GLuint, GLenum, GLint *));
    LOAD_GL(glGetShaderInfoLog, void (APIENTRY *)(GLuint, GLsizei, GLsizei *, GLchar *));
    LOAD_GL(glDeleteShader, void (APIENTRY *)(GLuint));
    LOAD_GL(glCreateProgram, GLuint (APIENTRY *)(void));
    LOAD_GL(glAttachShader, void (APIENTRY *)(GLuint, GLuint));
    LOAD_GL(glLinkProgram, void (APIENTRY *)(GLuint));
    LOAD_GL(glGetProgramiv, void (APIENTRY *)(GLuint, GLenum, GLint *));
    LOAD_GL(glGetProgramInfoLog, void (APIENTRY *)(GLuint, GLsizei, GLsizei *, GLchar *));
    LOAD_GL(glUseProgram, void (APIENTRY *)(GLuint));
    LOAD_GL(glDeleteProgram, void (APIENTRY *)(GLuint));
    LOAD_GL(glGetUniformLocation, GLint (APIENTRY *)(GLuint, const GLchar *));
    LOAD_GL(glUniform1i, void (APIENTRY *)(GLint, GLint));
    LOAD_GL(glUniform1f, void (APIENTRY *)(GLint, GLfloat));
    LOAD_GL(glUniform2f, void (APIENTRY *)(GLint, GLfloat, GLfloat));
    LOAD_GL(glUniformMatrix4fv, void (APIENTRY *)(GLint, GLsizei, GLboolean, const GLfloat *));
    LOAD_GL(glGenFramebuffers, void (APIENTRY *)(GLsizei, GLuint *));
    LOAD_GL(glDeleteFramebuffers, void (APIENTRY *)(GLsizei, const GLuint *));
    LOAD_GL(glBindFramebuffer, void (APIENTRY *)(GLenum, GLuint));
    LOAD_GL(glFramebufferTexture2D, void (APIENTRY *)(GLenum, GLenum, GLenum, GLuint, GLint));
    LOAD_GL(glCheckFramebufferStatus, GLenum (APIENTRY *)(GLenum));
    LOAD_GL(glBlendFuncSeparate, void (APIENTRY *)(GLenum, GLenum, GLenum, GLenum));
    /* Optional helpers; not all old drivers export these. */
    p_glBlendEquationSeparate = (void (APIENTRY *)(GLenum, GLenum))gl_load("glBlendEquationSeparate");
    p_glBlendEquation = (void (APIENTRY *)(GLenum))gl_load("glBlendEquation");
    p_glBindVertexArray = (void (APIENTRY *)(GLuint))gl_load("glBindVertexArray");
    p_glBindBuffer = (void (APIENTRY *)(GLenum, GLuint))gl_load("glBindBuffer");
    return true;
}

static char *read_text_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len < 0 || len > 1024 * 1024) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

/* RetroArch single-pass GLSL files contain both stages inside
 * #if defined(VERTEX) / #elif defined(FRAGMENT) blocks. Insert the matching
 * define after an optional #version line, leave #if blocks intact, drop
 * #pragma parameter metadata, and default versionless files to GLSL 130 so
 * texture(..., bias) and in/out qualifiers work on modern desktop GL. */
static bool span_contains(const char *s, size_t len, const char *needle) {
    size_t nl = strlen(needle);
    if (nl == 0 || len < nl) return false;
    for (size_t i = 0; i + nl <= len; i++)
        if (!memcmp(s + i, needle, nl)) return true;
    return false;
}

static char *build_stage_source(const char *raw, bool vertex) {
    size_t raw_len = strlen(raw);
    size_t cap = raw_len + 512;
    char *out = (char *)malloc(cap);
    if (!out) return NULL;
    size_t o = 0;
    bool found_version = false;
    bool in_block_comment = false;
    /* Copy leading lines, preserving an existing #version if present. */
    const char *p = raw;
    bool first_line = true;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p + 1) : strlen(p);
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        size_t srem = len > (size_t)(s - p) ? len - (size_t)(s - p) : 0;
        if (in_block_comment) {
            size_t cp = (size_t)(eol ? eol - p + 1 : (long)strlen(p));
            if (o + cp >= cap) { free(out); return NULL; }
            memcpy(out + o, p, cp); o += cp;
            if (span_contains(s, srem, "*/")) in_block_comment = false;
            p = eol ? eol + 1 : p + strlen(p);
            first_line = false;
            continue;
        }
        if (!found_version && !strncmp(s, "#version", 8)) {
            memcpy(out + o, p, (size_t)(eol ? eol - p + 1 : (long)strlen(p))); o += (size_t)(eol ? eol - p + 1 : (long)strlen(p));
            found_version = true;
            const char *def = vertex ? "#define VERTEX 1\n#define PARAMETER_UNIFORM 1\n"
                                     : "#define FRAGMENT 1\n#define PARAMETER_UNIFORM 1\n";
            size_t dl = strlen(def);
            if (o + dl >= cap) { free(out); return NULL; }
            memcpy(out + o, def, dl); o += dl;
            p = eol ? eol + 1 : p + strlen(p);
            first_line = false;
            break;
        }
        /* Look for the version line anywhere near the top (after comments). */
        if (len > 0 && (!strncmp(s, "//", 2) || !strncmp(s, "/*", 2) || *s == '\n' || *s == '\r')) {
            size_t cp = (size_t)(eol ? eol - p + 1 : (long)strlen(p));
            if (o + cp >= cap) { free(out); return NULL; }
            memcpy(out + o, p, cp); o += cp;
            if (!strncmp(s, "/*", 2) && !span_contains(s + 2, srem > 2 ? srem - 2 : 0, "*/"))
                in_block_comment = true;
            p = eol ? eol + 1 : p + strlen(p);
            first_line = false;
            continue;
        }
        break;
    }
    if (!found_version) {
        /* Put #version and stage define at the very top. */
        const char *def = vertex ? "#version 130\n#define VERTEX 1\n#define PARAMETER_UNIFORM 1\n"
                                 : "#version 130\n#define FRAGMENT 1\n#define PARAMETER_UNIFORM 1\n";
        size_t dl = strlen(def);
        memmove(out + dl, out, o);
        o += dl;
        if (dl >= cap) { free(out); return NULL; }
        memcpy(out, def, dl);
    }
    if (!first_line) { /* nothing */ }
    p = (p >= raw && p <= raw + raw_len) ? p : raw;
    /* If we stopped at the first non-comment line, p points there. */
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p + 1) : strlen(p);
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        if (!strncmp(s, "#pragma parameter", 17)) {
            /* Preserve line numbering with a blank line. */
            if (o + 1 >= cap) { free(out); return NULL; }
            out[o++] = '\n';
        } else {
            if (o + len + 1 >= cap) { free(out); return NULL; }
            memcpy(out + o, p, len); o += len;
        }
        p = eol ? eol + 1 : p + strlen(p);
    }
    out[o] = '\0';
    return out;
}

static GLuint compile_stage(GLenum type, const char *src, char *error, size_t error_size) {
    GLuint sh = p_glCreateShader(type);
    if (!sh) return 0;
    const GLchar *s = (const GLchar *)src;
    p_glShaderSource(sh, 1, &s, NULL);
    p_glCompileShader(sh);
    GLint ok = 0;
    p_glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char logbuf[2048] = {0};
        p_glGetShaderInfoLog(sh, (GLsizei)sizeof(logbuf) - 1, NULL, logbuf);
        shader_error(error, error_size, "%s: %s", type == GL_VERTEX_SHADER ? "vertex" : "fragment", logbuf);
        p_glDeleteShader(sh);
        return 0;
    }
    return sh;
}

static GLuint link_program(GLuint vs, GLuint fs, char *error, size_t error_size) {
    GLuint prog = p_glCreateProgram();
    if (!prog) return 0;
    p_glAttachShader(prog, vs);
    p_glAttachShader(prog, fs);
    p_glBindAttribLocation(prog, 0, "VertexCoord");
    p_glBindAttribLocation(prog, 1, "TexCoord");
    p_glBindAttribLocation(prog, 2, "COLOR");
    p_glBindAttribLocation(prog, 2, "Color");
    p_glLinkProgram(prog);
    GLint ok = 0;
    p_glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        char logbuf[2048] = {0};
        p_glGetProgramInfoLog(prog, (GLsizei)sizeof(logbuf) - 1, NULL, logbuf);
        shader_error(error, error_size, "link: %s", logbuf);
        p_glDeleteProgram(prog);
        return 0;
    }
    return prog;
}

static char *trim_ws(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = '\0';
    return s;
}

static void parse_preset_kv(const char *text, PresetKV *kv, int *nkv) {
    *nkv = 0;
    const char *p = text;
    while (*p && *nkv < MAX_PRESET_KV) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        char *s = trim_ws(line);
        if (*s && *s != '#') {
            /* Strip comments that begin after whitespace. */
            for (char *q = s; *q; q++) {
                if (*q == '#' && q > s && (q[-1] == ' ' || q[-1] == '\t')) {
                    *q = '\0';
                    break;
                }
            }
            char *eq = strchr(s, '=');
            if (eq) {
                *eq = '\0';
                char *key = trim_ws(s);
                char *val = trim_ws(eq + 1);
                size_t vl = strlen(val);
                if (vl >= 2 && ((val[0] == '"' && val[vl - 1] == '"') ||
                                (val[0] == '\'' && val[vl - 1] == '\''))) {
                    val[vl - 1] = '\0';
                    val++;
                }
                if (*key) {
                    snprintf(kv[*nkv].key, sizeof(kv[0].key), "%s", key);
                    snprintf(kv[*nkv].value, sizeof(kv[0].value), "%s", val);
                    (*nkv)++;
                }
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static const char *preset_get(const PresetKV *kv, int nkv, const char *key) {
    for (int i = 0; i < nkv; i++)
        if (!strcmp(kv[i].key, key)) return kv[i].value;
    return NULL;
}

static bool preset_get_index(const PresetKV *kv, int nkv, const char *prefix,
                             int idx, const char *suffix, char *out,
                             size_t out_size) {
    char key[MAX_NAME];
    snprintf(key, sizeof(key), "%s%d%s", prefix, idx, suffix ? suffix : "");
    const char *v = preset_get(kv, nkv, key);
    if (!v) return false;
    snprintf(out, out_size, "%s", v);
    return true;
}

static void normalize_path(const char *in, char *out, size_t out_size) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", in);
    char *parts[256];
    int nparts = 0;
    bool absolute = (tmp[0] == '/' || tmp[0] == '\\');
    char drive[4] = "";
    char *p = tmp;
    if (((p[0] >= 'A' && p[0] <= 'Z') || (p[0] >= 'a' && p[0] <= 'z')) &&
        p[1] == ':') {
        drive[0] = p[0]; drive[1] = ':'; drive[2] = '\0';
        p += 2;
        if (*p == '/' || *p == '\\') p++;
    }
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        if (!*p) break;
        char *start = p;
        while (*p && *p != '/' && *p != '\\') p++;
        if (*p) *p++ = '\0';
        if (!strcmp(start, ".")) continue;
        if (!strcmp(start, "..")) {
            if (nparts > 0) nparts--;
            continue;
        }
        if (nparts < 256) parts[nparts++] = start;
    }
    size_t o = 0;
    out[0] = '\0';
    if (drive[0]) {
        int n = snprintf(out, out_size, "%s", drive);
        if (n > 0) o = (size_t)n;
    } else if (absolute) {
        if (o + 1 < out_size) out[o++] = '/';
    }
    for (int i = 0; i < nparts; i++) {
        int n = snprintf(out + o, out_size > o ? out_size - o : 0,
                         "%s%s", i ? "/" : "", parts[i]);
        if (n <= 0 || o + (size_t)n >= out_size) break;
        o += (size_t)n;
    }
}

static void resolve_relative_path(const char *preset_path, const char *rel,
                                  char *out, size_t out_size) {
    if (!rel || !*rel) { out[0] = '\0'; return; }
    if (rel[0] == '/' || rel[0] == '\\' ||
        ((rel[0] && rel[1] == ':'))) {
        normalize_path(rel, out, out_size);
        return;
    }
    char dir[2048];
    snprintf(dir, sizeof(dir), "%s", preset_path ? preset_path : "");
    char *slash = strrchr(dir, '/');
    char *bslash = strrchr(dir, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) *slash = '\0'; else snprintf(dir, sizeof(dir), ".");
    char joined[4096];
    snprintf(joined, sizeof(joined), "%s/%s", dir, rel);
    normalize_path(joined, out, out_size);
}

static void parse_shader_params(const char *raw, PassProgram *pp,
                                const PresetKV *kv, int nkv) {
    pp->nparams = 0;
    const char *p = raw;
    while (*p && pp->nparams < MAX_PARAMS) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = '\0';
        const char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (!strncmp(s, "#pragma parameter", 17)) {
            char name[MAX_NAME] = {0};
            float def = 0.0f;
            if (sscanf(s + 17, " %79s \"%*[^\"]\" %f", name, &def) >= 2) {
                const char *ov = preset_get(kv, nkv, name);
                if (ov) def = (float)strtod(ov, NULL);
                snprintf(pp->params[pp->nparams].name, MAX_NAME, "%s", name);
                pp->params[pp->nparams].value = def;
                pp->params[pp->nparams].loc = -1;
                pp->nparams++;
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
}

static const char *s_blit_vs =
    "#version 110\n"
    "attribute vec2 aPos;\n"
    "attribute vec2 aUv;\n"
    "varying vec2 vUv;\n"
    "void main() {\n"
    "  vUv = aUv;\n"
    "  gl_Position = vec4(aPos, 0.0, 1.0);\n"
    "}\n";
/* HDR grading skips human/Kitsune skin colors.  These are the exact SNES
 * RGB555 values expanded to 8-bit: the shared human field-sprite skin tones
 * from OBJ palette 0 ($522900, $8C5A29, $CEA56B) plus the human portrait
 * palette's warm skin gradient ($291000..$D69439).  A small tolerance keeps
 * skin protected under linear filtering without catching unrelated colors. */
static const char *s_blit_fs =
    "#version 110\n"
    "uniform sampler2D uTex;\n"
    "uniform int uHdr;\n"
    "uniform int uWeather;\n"
    "uniform vec2 uTexelSize;\n"
    "uniform vec2 uLogicalSize;\n"
    "uniform float uSharpen;\n"
    "uniform vec2 uLampPos;\n"
    "uniform int uLampOn;\n"
    "uniform float uTime;\n"
    "uniform vec2 uScroll;\n"
    "varying vec2 vUv;\n"
    "bool skinNear(vec3 c, vec3 k) {\n"
    "  return abs(c.r - k.r) < 0.04 && abs(c.g - k.g) < 0.04 &&\n"
    "         abs(c.b - k.b) < 0.04;\n"
    "}\n"
    "float hash11(float n) {\n"
    "  n = fract(n * 0.1031);\n"
    "  n *= n + 33.33;\n"
    "  n *= n + n;\n"
    "  return fract(n);\n"
    "}\n"
    "float rainLayer(vec2 p, float scrollY, float time, float spacing,\n"
    "                float seed, float smin, float smax, float lmin,\n"
    "                float lmax, float wind, float amt) {\n"
    "  /* p.x is world-anchored; p.y stays screen-space so the vertical wrap\n"
    "   * happens at the screen edges instead of popping mid-screen. */\n"
    "  float cx = floor(p.x / spacing);\n"
    "  float r1 = hash11(cx + seed * 17.0);\n"
    "  float r2 = hash11(cx * 3.1 + seed * 29.0);\n"
    "  float r3 = hash11(cx * 5.7 + seed * 43.0);\n"
    "  float r4 = hash11(cx * 9.3 + seed * 61.0);\n"
    "  float r5 = hash11(cx * 11.9 + seed * 83.0);\n"
    "  float dropx = (cx + 0.28 + 0.44 * r1) * spacing;\n"
    "  float speed = mix(smin, smax, r2);\n"
    "  float len = mix(lmin, lmax, r3);\n"
    "  float span = uLogicalSize.y + len * 2.0;\n"
    "  float y = mod(r4 * span + time * speed - scrollY, span) - len;\n"
    "  float slx = dropx + (p.y - y) * wind;\n"
    "  if (abs(p.x - slx) > 0.62) return 0.0;\n"
    "  if (p.y < y || p.y > y + len) return 0.0;\n"
    "  float along = (p.y - y) / max(len, 0.001);\n"
    "  float v = 0.45;\n"
    "  if (along > 0.55) v = 0.72;\n"
    "  if (along > 0.88) v = 1.0;\n"
    "  return amt * v * (0.75 + 0.5 * r5);\n"
    "}\n"
    "float splash(vec2 p, float time, float cw, float chh) {\n"
    "  vec2 cell = floor(p / vec2(cw, chh));\n"
    "  float h1 = hash11(cell.x * 127.1 + cell.y * 311.7 + 7.0);\n"
    "  float h2 = hash11(cell.x * 269.5 + cell.y * 183.3 + 8.7);\n"
    "  float h3 = hash11(cell.x * 419.2 + cell.y * 371.9 + 10.1);\n"
    "  float h4 = hash11(cell.x * 761.3 + cell.y * 211.7 + 12.3);\n"
    "  float per = 0.75 + 0.55 * h1;\n"
    "  float cyc = fract(time / per + h2);\n"
    "  float dur = 0.17;\n"
    "  if (cyc >= dur) return 0.0;\n"
    "  float prog = cyc / dur;\n"
    "  vec2 ctr = floor((cell + vec2(0.25 + 0.5 * h3, 0.25 + 0.5 * h4)) *\n"
    "                   vec2(cw, chh)) + 0.5;\n"
    "  vec2 d = abs(p - ctr);\n"
    "  float dist = d.x + d.y * 2.0;\n"
    "  float stage = floor(prog * 3.0);\n"
    "  if (stage < 0.5) {\n"
    "    if (dist <= 1.0) return 0.38;\n"
    "  } else if (stage < 1.5) {\n"
    "    if (dist <= 2.5 && dist > 1.5) return 0.27;\n"
    "    if (dist <= 0.5) return 0.11;\n"
    "  } else {\n"
    "    if (dist <= 3.5 && dist > 2.5) return 0.15;\n"
    "  }\n"
    "  return 0.0;\n"
    "}\n"
    "float bayer4(vec2 p) {\n"
    "  vec2 q = floor(p);\n"
    "  float lo = mod(2.0 * mod(q.x, 2.0) + 3.0 * mod(q.y, 2.0), 4.0);\n"
    "  float hi = mod(2.0 * mod(floor(q.x * 0.5), 2.0) + 3.0 * mod(floor(q.y * 0.5), 2.0), 4.0);\n"
    "  return (4.0 * lo + hi + 0.5) / 16.0;\n"
    "}\n"
    "bool isHumanSkin(vec3 c) {\n"
    "  return skinNear(c, vec3(0.321569, 0.160784, 0.000000)) ||\n"
    "         skinNear(c, vec3(0.549020, 0.352941, 0.160784)) ||\n"
    "         skinNear(c, vec3(0.807843, 0.647059, 0.419608)) ||\n"
    "         skinNear(c, vec3(0.160784, 0.062745, 0.000000)) ||\n"
    "         skinNear(c, vec3(0.290196, 0.094118, 0.000000)) ||\n"
    "         skinNear(c, vec3(0.419608, 0.160784, 0.000000)) ||\n"
    "         skinNear(c, vec3(0.482353, 0.223529, 0.000000)) ||\n"
    "         skinNear(c, vec3(0.549020, 0.290196, 0.031373)) ||\n"
    "         skinNear(c, vec3(0.611765, 0.321569, 0.062745)) ||\n"
    "         skinNear(c, vec3(0.709804, 0.388235, 0.094118)) ||\n"
    "         skinNear(c, vec3(0.776471, 0.482353, 0.129412)) ||\n"
    "         skinNear(c, vec3(0.839216, 0.580392, 0.223529));\n"
    "}\n"
    "void main() {\n"
    "  vec4 s = texture2D(uTex, vUv);\n"
    "  vec3 c = s.rgb;\n"
    "  bool skin = isHumanSkin(c);\n"
    "  if (uSharpen > 0.001) {\n"
    "    vec3 n  = texture2D(uTex, vUv + vec2(0.0, uTexelSize.y)).rgb;\n"
    "    vec3 so = texture2D(uTex, vUv - vec2(0.0, uTexelSize.y)).rgb;\n"
    "    vec3 e  = texture2D(uTex, vUv + vec2(uTexelSize.x, 0.0)).rgb;\n"
    "    vec3 w  = texture2D(uTex, vUv - vec2(uTexelSize.x, 0.0)).rgb;\n"
    "    vec3 blur = (n + so + e + w + c * 2.0) / 6.0;\n"
    "    c = clamp(c + (c - blur) * (uSharpen * 1.5), 0.0, 1.0);\n"
    "  }\n"
    "  if (uHdr != 0 && !skin) {\n"
    "    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));\n"
    "    /* Moody cinematic grade: low saturation, deep blacks, cool teal-leaning\n"
    "     * shadows, warm amber highlights and a subtle edge vignette. */\n"
    "    c = mix(vec3(l), c, 1.10);\n"
    "    c = clamp(c, 0.0, 1.0);\n"
    "    c = pow(c, vec3(1.24));\n"
    "    float shadow = 1.0 - clamp(l / 0.58, 0.0, 1.0);\n"
    "    shadow *= shadow;\n"
    "    float high = clamp((l - 0.44) / 0.56, 0.0, 1.0);\n"
    "    high *= high;\n"
    "    /* Fade the cool shadow tint out near pure black so blacks stay deep. */\n"
    "    float tint = shadow * smoothstep(0.0, 0.12, l);\n"
    "    c += vec3(-0.020, 0.010, 0.055) * tint;\n"
    "    c += vec3(0.050, 0.016, -0.026) * high;\n"
    "    c = clamp(c, 0.0, 1.0);\n"
    "    float vig = 1.0 - 0.16 * smoothstep(0.35, 0.75, distance(vUv, vec2(0.5, 0.5)));\n"
    "    c *= vig;\n"
    "  }\n"
    "  if (uWeather != 0) {\n"
    "    /* Overcast rain ambience: dim and cool the scene first, then add the\n"
    "     * warm street-lamp pools on top so the lamps pop with more contrast. */\n"
    "    c *= vec3(0.80, 0.84, 0.92);\n"
    "    if (!skin && uLampOn != 0) {\n"
    "      /* Soft warm street-lamp light, quantised to the SNES pixel grid and\n"
    "       * Bayer-dithered so it sits in the artwork's palette style.  The\n"
    "       * detected lamp glass marks the source; the pool sits below it on\n"
    "       * the sidewalk/asphalt and a small halo softens the lamp head. */\n"
    "      vec2 lp = floor(vUv * uLogicalSize);\n"
    "      vec2 luv = (lp + 0.5) / uLogicalSize;\n"
    "      float aspect = uLogicalSize.x / uLogicalSize.y;\n"
    "      vec2 lamp = uLampPos;\n"
    "      vec2 ld = vec2((luv.x - lamp.x) * aspect, luv.y - lamp.y);\n"
    "      vec2 poolc = vec2(lamp.x, lamp.y - 0.23);\n"
    "      vec2 pd = vec2((luv.x - poolc.x) * aspect, luv.y - poolc.y);\n"
    "      vec2 q = vec2(pd.x / 0.34, pd.y / 0.18);\n"
    "      float pool = clamp(1.0 - length(q), 0.0, 1.0);\n"
    "      pool *= pool;\n"
    "      float halo = exp(-dot(ld, ld) * 240.0);\n"
    "      float amt = pool * 0.36 + halo * 0.40;\n"
    "      float t = clamp(amt / 0.76, 0.0, 1.0);\n"
    "      /* Keep the light off the out-of-bounds black backdrop and keep it\n"
    "       * proportional to the surface so dark textures stay visible. */\n"
    "      t *= smoothstep(0.02, 0.10, max(s.r, max(s.g, s.b)));\n"
    "      t = floor(t * 5.0 + bayer4(lp)) / 5.0;\n"
    "      vec3 light = vec3(1.0, 0.82, 0.52) * (t * 0.76);\n"
    "      c = 1.0 - (1.0 - c) * (1.0 - light);\n"
    "      c = clamp(c, 0.0, 1.0);\n"
    "    }\n"
    "    /* Pixel-art rain overlay: slanted 1px streaks on the logical grid plus\n"
    "     * tiny stepped ground splashes.  Anchored to world scroll (rain falls\n"
    "     * through the scene rather than staying glued to the screen) and\n"
    "     * screen-blended so the scene texture stays visible. */\n"
    "    vec2 rp = floor(vec2(vUv.x, 1.0 - vUv.y) * uLogicalSize) + 0.5;\n"
    "    vec2 world = rp + uScroll;\n"
    "    float surf = smoothstep(0.02, 0.10, max(s.r, max(s.g, s.b)));\n"
    "    if (surf > 0.001) {\n"
    "      float streak = rainLayer(vec2(world.x, rp.y), uScroll.y, uTime,\n"
    "                               6.0, 1.0, 130.0, 175.0,\n"
    "                               3.0, 6.0, 0.15, 0.20);\n"
    "      streak += rainLayer(vec2(world.x, rp.y), uScroll.y, uTime,\n"
    "                          10.0, 2.0, 200.0, 275.0,\n"
    "                          6.0, 10.0, 0.19, 0.28);\n"
    "      streak += rainLayer(vec2(world.x, rp.y), uScroll.y, uTime,\n"
    "                          17.0, 3.0, 290.0, 380.0,\n"
    "                          10.0, 15.0, 0.23, 0.33);\n"
    "      float spl = splash(world, uTime, 18.0, 14.0);\n"
    "      streak = min(streak, 0.60) * surf;\n"
    "      spl = min(spl, 0.40) * surf;\n"
    "      vec3 rainLight = vec3(0.58, 0.72, 0.90) * streak +\n"
    "                       vec3(0.72, 0.82, 0.96) * spl;\n"
    "      c = 1.0 - (1.0 - c) * (1.0 - clamp(rainLight, vec3(0.0), vec3(1.0)));\n"
    "      c = clamp(c, 0.0, 1.0);\n"
    "    }\n"
    "  }\n"
    "  gl_FragColor = vec4(c, 1.0);\n"
    "}\n";
static bool ensure_blit_program(char *error, size_t error_size) {
    if (s_blit_program) return true;
    GLuint vs = compile_stage(GL_VERTEX_SHADER, s_blit_vs, error, error_size);
    if (!vs) return false;
    GLuint fs = compile_stage(GL_FRAGMENT_SHADER, s_blit_fs, error, error_size);
    if (!fs) { p_glDeleteShader(vs); return false; }
    GLuint prog = p_glCreateProgram();
    if (!prog) { p_glDeleteShader(vs); p_glDeleteShader(fs); return false; }
    p_glAttachShader(prog, vs);
    p_glAttachShader(prog, fs);
    p_glBindAttribLocation(prog, 0, "aPos");
    p_glBindAttribLocation(prog, 1, "aUv");
    p_glLinkProgram(prog);
    GLint ok = 0;
    p_glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    if (!ok) {
        char logbuf[1024] = {0};
        p_glGetProgramInfoLog(prog, (GLsizei)sizeof(logbuf) - 1, NULL, logbuf);
        shader_error(error, error_size, "blit link: %s", logbuf);
        p_glDeleteProgram(prog);
        return false;
    }
    s_blit_program = prog;
    s_blit_tex = p_glGetUniformLocation(prog, "uTex");
    s_blit_hdr = p_glGetUniformLocation(prog, "uHdr");
    s_blit_weather = p_glGetUniformLocation(prog, "uWeather");
    s_blit_sharpen = p_glGetUniformLocation(prog, "uSharpen");
    s_blit_texel = p_glGetUniformLocation(prog, "uTexelSize");
    s_blit_lamp_pos = p_glGetUniformLocation(prog, "uLampPos");
    s_blit_lamp_on = p_glGetUniformLocation(prog, "uLampOn");
    s_blit_logical = p_glGetUniformLocation(prog, "uLogicalSize");
    s_blit_time = p_glGetUniformLocation(prog, "uTime");
    s_blit_scroll = p_glGetUniformLocation(prog, "uScroll");
    return true;
}

static void delete_pass_resources(PassProgram *pp) {
    if (!pp) return;
    if (pp->program && p_glDeleteProgram) { p_glDeleteProgram(pp->program); pp->program = 0; }
    if (pp->tex && p_glDeleteTextures) { p_glDeleteTextures(1, &pp->tex); pp->tex = 0; }
    if (pp->fbo && p_glDeleteFramebuffers) { p_glDeleteFramebuffers(1, &pp->fbo); pp->fbo = 0; }
    pp->out_w = pp->out_h = 0;
    pp->in_w = pp->in_h = 0;
}

static void delete_gl_resources(void) {
    if (!p_glDeleteProgram) return;
    for (int i = 0; i < MAX_PASSES; i++) delete_pass_resources(&s_pass[i]);
    s_npasses = 0;
    if (s_blit_program) {
        p_glDeleteProgram(s_blit_program);
        s_blit_program = 0;
        s_blit_tex = -1;
        s_blit_hdr = -1;
        s_blit_weather = -1;
        s_blit_sharpen = -1;
        s_blit_texel = -1;
        s_blit_lamp_pos = -1;
        s_blit_lamp_on = -1;
        s_blit_logical = -1;
        s_blit_time = -1;
        s_blit_scroll = -1;
    }
    if (s_src_tex && p_glDeleteTextures) { p_glDeleteTextures(1, &s_src_tex); s_src_tex = 0; }
    s_src_w = s_src_h = 0;
}

bool shader_gl_init(SDL_Window *window, SDL_Renderer *renderer) {
    s_window = window;
    s_renderer = renderer;
    s_available = false;
    if (!window || !renderer) return false;
    SDL_RendererInfo info;
    if (SDL_GetRendererInfo(renderer, &info) != 0 || !info.name ||
        strcasecmp(info.name, "opengl") != 0) {
        SR_LOG_INFO("shader: OpenGL renderer not active (renderer=%s); shaders unavailable",
                    info.name ? info.name : "?");
        return false;
    }
    if (!load_gl_functions()) {
        SR_LOG_WARN("shader: required OpenGL entry points unavailable");
        return false;
    }
    char err[200] = "";
    if (!ensure_blit_program(err, sizeof(err))) {
        SR_LOG_WARN("shader: builtin blit/HDR shader failed: %s", err);
        return false;
    }
    s_available = true;
    return true;
}

void shader_gl_shutdown(void) {
    if (s_available) delete_gl_resources();
    free(s_convert_buf);
    s_convert_buf = NULL;
    s_convert_cap = 0;
    s_available = false;
    s_active = false;
    s_hdr_enabled = false;
    s_weather_enabled = false;
    s_sharpen_enabled = false;
    s_sharpen_level = 0;
    s_window = NULL;
    s_renderer = NULL;
}

bool shader_gl_available(void) { return s_available; }
bool shader_gl_hdr_enabled(void) { return s_hdr_enabled; }
void shader_gl_set_hdr(bool enabled) { s_hdr_enabled = enabled; }
bool shader_gl_weather_enabled(void) { return s_weather_enabled; }
void shader_gl_set_weather(bool enabled) { s_weather_enabled = enabled; }
void shader_gl_set_sharpen(bool enabled, int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_sharpen_enabled = enabled && percent > 0;
    s_sharpen_level = percent;
}
void shader_gl_set_filter(bool linear) {
    s_linear_filter = linear;
    if (s_available && s_src_tex && p_glBindTexture) {
        p_glBindTexture(GL_TEXTURE_2D, s_src_tex);
        GLint mode = linear ? GL_LINEAR : GL_NEAREST;
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
    }
}
bool shader_gl_active(void) {
    return s_available && (s_hdr_enabled || s_weather_enabled ||
        s_sharpen_enabled ||
        (s_active && s_npasses > 0 && s_pass[0].program != 0));
}

void shader_gl_clear(void) {
    s_active = false;
    for (int i = 0; i < MAX_PASSES; i++) delete_pass_resources(&s_pass[i]);
    memset(s_pass, 0, sizeof(s_pass));
    s_npasses = 0;
}
static bool compile_pass_file(const char *path, PassProgram *pp,
                              const PresetKV *kv, int nkv,
                              char *error, size_t error_size) {
    char *raw = read_text_file(path, NULL);
    if (!raw) {
        shader_error(error, error_size, "could not read shader %s", path);
        return false;
    }
    parse_shader_params(raw, pp, kv, nkv);
    char *vsrc = build_stage_source(raw, true);
    char *fsrc = build_stage_source(raw, false);
    free(raw);
    if (!vsrc || !fsrc) {
        free(vsrc); free(fsrc);
        shader_error(error, error_size, "out of memory preprocessing %s", path);
        return false;
    }
    GLuint vs = compile_stage(GL_VERTEX_SHADER, vsrc, error, error_size);
    GLuint fs = vs ? compile_stage(GL_FRAGMENT_SHADER, fsrc, error, error_size) : 0;
    free(vsrc); free(fsrc);
    if (!vs || !fs) {
        if (vs) p_glDeleteShader(vs);
        if (fs) p_glDeleteShader(fs);
        if (!error || error_size == 0 || !error[0])
            shader_error(error, error_size, "compile failed for %s", path);
        return false;
    }
    GLuint prog = link_program(vs, fs, error, error_size);
    p_glDeleteShader(vs);
    p_glDeleteShader(fs);
    if (!prog) return false;
    pp->program = prog;
    pp->u_mvp = p_glGetUniformLocation(prog, "MVPMatrix");
    pp->u_tex = p_glGetUniformLocation(prog, "Texture");
    if (pp->u_tex < 0) pp->u_tex = p_glGetUniformLocation(prog, "s_p");
    pp->u_outsize = p_glGetUniformLocation(prog, "OutputSize");
    pp->u_texsize = p_glGetUniformLocation(prog, "TextureSize");
    pp->u_insize = p_glGetUniformLocation(prog, "InputSize");
    pp->u_framecount = p_glGetUniformLocation(prog, "FrameCount");
    pp->u_framedir = p_glGetUniformLocation(prog, "FrameDirection");
    pp->u_frametime = p_glGetUniformLocation(prog, "FrameTime");
    for (int i = 0; i < pp->nparams; i++)
        pp->params[i].loc = p_glGetUniformLocation(prog, pp->params[i].name);
    return true;
}

static void add_sampler_binding(PassProgram *pp, const char *base,
                                int kind, int pass_index) {
    if (!base || !*base || pp->nbindings >= MAX_BINDINGS) return;
    char name[128], ts[128], is[128];
    snprintf(name, sizeof(name), "%sTexture", base);
    snprintf(ts, sizeof(ts), "%sTextureSize", base);
    snprintf(is, sizeof(is), "%sInputSize", base);
    GLint loc = p_glGetUniformLocation(pp->program, name);
    GLint ts_loc = p_glGetUniformLocation(pp->program, ts);
    GLint is_loc = p_glGetUniformLocation(pp->program, is);
    if (loc < 0 && ts_loc < 0 && is_loc < 0) return;
    SamplerBinding *b = &pp->bindings[pp->nbindings++];
    b->kind = kind;
    b->pass_index = pass_index;
    b->loc = loc;
    b->texsize_loc = ts_loc;
    b->insize_loc = is_loc;
}

static void setup_pass_bindings(PassProgram *pp, int pass_idx) {
    pp->nbindings = 0;
    int p = pass_idx + 1;
    add_sampler_binding(pp, "Orig", 0, 0);
    add_sampler_binding(pp, "Original", 0, 0);
    if (p > 1) {
        char base[32];
        snprintf(base, sizeof(base), "PassPrev%d", p);
        add_sampler_binding(pp, base, 0, 0);
    }
    for (int j = 0; j < p - 1 && j < MAX_PASSES; j++) {
        char base[64];
        snprintf(base, sizeof(base), "Pass%d", j + 1);
        add_sampler_binding(pp, base, 1, j);
        snprintf(base, sizeof(base), "PassPrev%d", p - j - 1);
        add_sampler_binding(pp, base, 1, j);
        if (s_pass[j].alias[0])
            add_sampler_binding(pp, s_pass[j].alias, 1, j);
    }
}

static int scale_type_from_name(const char *s) {
    if (!s || !*s) return SCALE_INPUT;
    if (!strncasecmp(s, "viewport", 8)) return SCALE_VIEWPORT;
    if (!strncasecmp(s, "absolute", 8)) return SCALE_ABSOLUTE;
    if (!strncasecmp(s, "original", 8)) return SCALE_ORIGINAL;
    return SCALE_INPUT;
}

static bool parse_float_kv(const PresetKV *kv, int nkv, const char *prefix,
                           int idx, const char *suffix, double *out) {
    char tmp[128];
    if (!preset_get_index(kv, nkv, prefix, idx, suffix, tmp, sizeof(tmp)))
        return false;
    *out = strtod(tmp, NULL);
    return true;
}

static bool parse_bool_kv(const PresetKV *kv, int nkv, const char *prefix,
                          int idx, const char *suffix) {
    char tmp[128];
    if (!preset_get_index(kv, nkv, prefix, idx, suffix, tmp, sizeof(tmp)))
        return false;
    return !strcasecmp(tmp, "true") || !strcmp(tmp, "1") || !strcasecmp(tmp, "yes");
}

static bool load_preset(const char *preset_path, const char *raw,
                        char *error, size_t error_size) {
    PresetKV kv[MAX_PRESET_KV];
    int nkv = 0;
    parse_preset_kv(raw, kv, &nkv);
    const char *ns = preset_get(kv, nkv, "shaders");
    int count = ns ? atoi(ns) : 0;
    if (count <= 0) {
        shader_error(error, error_size, "preset has no shaders");
        return false;
    }
    if (count > MAX_PASSES) {
        shader_error(error, error_size, "preset uses %d passes (max %d)",
                     count, MAX_PASSES);
        return false;
    }
    s_npasses = count;
    for (int i = 0; i < count; i++) {
        PassProgram *pp = &s_pass[i];
        char rel[512], full[4096];
        if (!preset_get_index(kv, nkv, "shader", i, "", rel, sizeof(rel))) {
            shader_error(error, error_size, "preset missing shader%d", i);
            return false;
        }
        resolve_relative_path(preset_path, rel, full, sizeof(full));
        size_t rlen = strlen(rel);
        if (rlen >= 6 && !strcasecmp(rel + rlen - 6, ".glslp")) {
            shader_error(error, error_size, "nested presets are not supported: %s", rel);
            return false;
        }
        /* Scale setup. Missing scale_type means 1x input size. */
        pp->scale_tx = pp->scale_ty = SCALE_INPUT;
        pp->scale_x = pp->scale_y = 1.0;
        char stx[64], sty[64];
        bool has_scale = false;
        if (preset_get_index(kv, nkv, "scale_type", i, "", stx, sizeof(stx))) {
            pp->scale_tx = pp->scale_ty = scale_type_from_name(stx);
            has_scale = true;
        } else {
            if (preset_get_index(kv, nkv, "scale_type_x", i, "", stx, sizeof(stx))) {
                pp->scale_tx = scale_type_from_name(stx);
                has_scale = true;
            }
            if (preset_get_index(kv, nkv, "scale_type_y", i, "", sty, sizeof(sty))) {
                pp->scale_ty = scale_type_from_name(sty);
                has_scale = true;
            }
        }
        if (has_scale) {
            double sx = 1.0, sy = 1.0;
            if (parse_float_kv(kv, nkv, "scale", i, "", &sx)) sy = sx;
            parse_float_kv(kv, nkv, "scale_x", i, "", &sx);
            parse_float_kv(kv, nkv, "scale_y", i, "", &sy);
            pp->scale_x = sx;
            pp->scale_y = sy;
        }
        pp->linear = parse_bool_kv(kv, nkv, "filter_linear", i, "");
        pp->fp_fbo = parse_bool_kv(kv, nkv, "float_framebuffer", i, "");
        pp->scale_explicit = has_scale;
        if (preset_get_index(kv, nkv, "alias", i, "", pp->alias, sizeof(pp->alias))) {
            /* alias stored as-is */
        }
        if (!compile_pass_file(full, pp, kv, nkv, error, error_size)) return false;
        setup_pass_bindings(pp, i);
    }
    /* A final pass without an explicit scale renders at the viewport, like
     * RetroArch's backbuffer pass. When combined, the earlier preset's last
     * pass carries an explicit input-sized scale instead. */
    PassProgram *last = &s_pass[count - 1];
    if (!last->scale_explicit) {
        last->scale_tx = last->scale_ty = SCALE_VIEWPORT;
        last->scale_x = last->scale_y = 1.0;
    }
    return true;
}

static bool load_single_shader(const char *path, char *error, size_t error_size) {
    PassProgram *pp = &s_pass[0];
    memset(&s_pass, 0, sizeof(s_pass));
    s_npasses = 1;
    pp->scale_tx = pp->scale_ty = SCALE_VIEWPORT;
    pp->scale_x = pp->scale_y = 1.0;
    pp->scale_explicit = true;
    pp->linear = s_linear_filter;
    if (!compile_pass_file(path, pp, NULL, 0, error, error_size)) return false;
    setup_pass_bindings(pp, 0);
    return true;
}

bool shader_gl_load(const char *path, char *error, size_t error_size) {
    if (error && error_size) error[0] = '\0';
    if (!s_available) {
        shader_error(error, error_size, "OpenGL renderer not active");
        return false;
    }
    shader_gl_clear();
    if (!path || !*path) return true;
    size_t plen = strlen(path);
    bool preset = plen >= 6 && !strcasecmp(path + plen - 6, ".glslp");
    bool ok = false;
    if (preset) {
        char *raw = read_text_file(path, NULL);
        if (!raw) {
            shader_error(error, error_size, "could not read preset %s", path);
            return false;
        }
        ok = load_preset(path, raw, error, error_size);
        free(raw);
    } else {
        ok = load_single_shader(path, error, error_size);
    }
    if (!ok) {
        shader_gl_clear();
        return false;
    }
    if (!ensure_blit_program(error, error_size)) {
        shader_gl_clear();
        return false;
    }
    s_active = true;
    SR_LOG_INFO("shader: loaded %s (%d pass%s)", path, s_npasses,
                s_npasses == 1 ? "" : "es");
    return true;
}
#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif

typedef struct GlSaved {
    GLint program, active_tex, fbo, vao, unpack, array_buf, unpack_row_length;
    GLint tex_bind[MAX_TEX_UNITS];
    GLint viewport[4];
    GLint blend_src_rgb, blend_dst_rgb, blend_src_a, blend_dst_a;
    GLint blend_eq_rgb, blend_eq_a;
    GLint attrib_en[3];
    GLboolean blend, depth, cull, scissor;
    GLboolean client_vertex, client_color, client_texcoord;
} GlSaved;

static void save_gl_state(GlSaved *s) {
    memset(s, 0, sizeof(*s));
    p_glGetIntegerv(GL_CURRENT_PROGRAM, &s->program);
    p_glGetIntegerv(GL_VIEWPORT, s->viewport);
    p_glGetIntegerv(GL_ACTIVE_TEXTURE, &s->active_tex);
    for (int i = 0; i < MAX_TEX_UNITS; i++) {
        p_glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        p_glGetIntegerv(GL_TEXTURE_BINDING_2D, &s->tex_bind[i]);
    }
    p_glActiveTexture(GL_TEXTURE0);
    p_glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &s->fbo);
    if (p_glBindVertexArray) p_glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &s->vao);
    p_glGetIntegerv(GL_UNPACK_ALIGNMENT, &s->unpack);
    p_glGetIntegerv(GL_UNPACK_ROW_LENGTH, &s->unpack_row_length);
    if (p_glBindBuffer) p_glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &s->array_buf);
    s->blend = p_glIsEnabled(GL_BLEND);
    s->depth = p_glIsEnabled(GL_DEPTH_TEST);
    s->cull = p_glIsEnabled(GL_CULL_FACE);
    s->scissor = p_glIsEnabled(GL_SCISSOR_TEST);
    p_glGetIntegerv(GL_BLEND_SRC_RGB, &s->blend_src_rgb);
    p_glGetIntegerv(GL_BLEND_DST_RGB, &s->blend_dst_rgb);
    p_glGetIntegerv(GL_BLEND_SRC_ALPHA, &s->blend_src_a);
    p_glGetIntegerv(GL_BLEND_DST_ALPHA, &s->blend_dst_a);
    p_glGetIntegerv(GL_BLEND_EQUATION_RGB, &s->blend_eq_rgb);
    p_glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &s->blend_eq_a);
    p_glGetBooleanv(GL_VERTEX_ARRAY, &s->client_vertex);
    p_glGetBooleanv(GL_COLOR_ARRAY, &s->client_color);
    p_glGetBooleanv(GL_TEXTURE_COORD_ARRAY, &s->client_texcoord);
    for (int i = 0; i < 3; i++) {
        GLint en = 0;
        if (p_glGetVertexAttribiv) p_glGetVertexAttribiv((GLuint)i, GL_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
        s->attrib_en[i] = en;
    }
    if (p_glBindVertexArray) p_glBindVertexArray(0);
    if (p_glBindBuffer) p_glBindBuffer(GL_ARRAY_BUFFER, 0);
}

static void restore_gl_state(GlSaved *s) {
    if (p_glBindVertexArray) p_glBindVertexArray((GLuint)s->vao);
    p_glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)s->fbo);
    p_glUseProgram((GLuint)s->program);
    p_glViewport(s->viewport[0], s->viewport[1], s->viewport[2], s->viewport[3]);
    if (s->blend) p_glEnable(GL_BLEND); else p_glDisable(GL_BLEND);
    p_glBlendFuncSeparate((GLenum)s->blend_src_rgb, (GLenum)s->blend_dst_rgb,
                          (GLenum)s->blend_src_a, (GLenum)s->blend_dst_a);
    if (p_glBlendEquationSeparate)
        p_glBlendEquationSeparate((GLenum)s->blend_eq_rgb, (GLenum)s->blend_eq_a);
    else if (p_glBlendEquation)
        p_glBlendEquation((GLenum)s->blend_eq_rgb);
    if (s->depth) p_glEnable(GL_DEPTH_TEST); else p_glDisable(GL_DEPTH_TEST);
    if (s->cull) p_glEnable(GL_CULL_FACE); else p_glDisable(GL_CULL_FACE);
    if (s->scissor) p_glEnable(GL_SCISSOR_TEST); else p_glDisable(GL_SCISSOR_TEST);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, s->unpack);
    p_glPixelStorei(GL_UNPACK_ROW_LENGTH, s->unpack_row_length);
    if (p_glBindBuffer) p_glBindBuffer(GL_ARRAY_BUFFER, (GLuint)s->array_buf);
    for (int i = 0; i < 3; i++) {
        if (s->attrib_en[i]) p_glEnableVertexAttribArray((GLuint)i);
        else p_glDisableVertexAttribArray((GLuint)i);
    }
    if (s->client_vertex) p_glEnableClientState(GL_VERTEX_ARRAY);
    else p_glDisableClientState(GL_VERTEX_ARRAY);
    if (s->client_color) p_glEnableClientState(GL_COLOR_ARRAY);
    else p_glDisableClientState(GL_COLOR_ARRAY);
    if (s->client_texcoord) p_glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    else p_glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    for (int i = 0; i < MAX_TEX_UNITS; i++) {
        p_glActiveTexture(GL_TEXTURE0 + (GLenum)i);
        p_glBindTexture(GL_TEXTURE_2D, (GLuint)s->tex_bind[i]);
    }
    p_glActiveTexture((GLenum)s->active_tex);
}

static const GLfloat s_quad_pos[12] = {
    -1.0f, -1.0f,  1.0f, -1.0f,  -1.0f, 1.0f,
     1.0f, -1.0f,  1.0f,  1.0f,  -1.0f, 1.0f
};
static const GLfloat s_quad_uv[12] = {
    0.0f, 0.0f,  1.0f, 0.0f,  0.0f, 1.0f,
    1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 1.0f
};
static const GLfloat s_quad_col[24] = {
    1,1,1,1, 1,1,1,1, 1,1,1,1,
    1,1,1,1, 1,1,1,1, 1,1,1,1
};

static bool ensure_src_texture(int w, int h) {
    if (!s_src_tex) {
        p_glGenTextures(1, &s_src_tex);
        if (!s_src_tex) return false;
        p_glBindTexture(GL_TEXTURE_2D, s_src_tex);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    if (s_src_w != w || s_src_h != h) {
        p_glBindTexture(GL_TEXTURE_2D, s_src_tex);
        p_glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA,
                       GL_UNSIGNED_BYTE, NULL);
        s_src_w = w;
        s_src_h = h;
    }
    return true;
}

static bool ensure_pass_fbo(PassProgram *pp, int w, int h) {
    if (pp->fbo && pp->tex && pp->out_w == w && pp->out_h == h) return true;
    if (pp->fbo) { p_glDeleteFramebuffers(1, &pp->fbo); pp->fbo = 0; }
    if (pp->tex) { p_glDeleteTextures(1, &pp->tex); pp->tex = 0; }
    p_glGenTextures(1, &pp->tex);
    if (!pp->tex) return false;
    p_glBindTexture(GL_TEXTURE_2D, pp->tex);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLint internal = pp->fp_fbo ? GL_RGBA16F : GL_RGBA;
    GLenum type = pp->fp_fbo ? GL_FLOAT : GL_UNSIGNED_BYTE;
    p_glTexImage2D(GL_TEXTURE_2D, 0, internal, w, h, 0, GL_RGBA, type, NULL);
    p_glGenFramebuffers(1, &pp->fbo);
    if (!pp->fbo) return false;
    p_glBindFramebuffer(GL_FRAMEBUFFER, pp->fbo);
    p_glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                             GL_TEXTURE_2D, pp->tex, 0);
    GLenum status = p_glCheckFramebufferStatus(GL_FRAMEBUFFER);
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        SR_LOG_WARN("shader: framebuffer incomplete (0x%x) for pass %dx%d",
                    (unsigned)status, w, h);
        p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
        p_glDeleteFramebuffers(1, &pp->fbo); pp->fbo = 0;
        return false;
    }
    pp->out_w = w;
    pp->out_h = h;
    return true;
}
static void pass_output_size(const PassProgram *pp, int orig_w, int orig_h,
                             int in_w, int in_h, int viewport_w, int viewport_h,
                             int *out_w, int *out_h) {
    double tw = (double)(pp->scale_tx == SCALE_INPUT ? in_w :
                         pp->scale_tx == SCALE_VIEWPORT ? viewport_w :
                         pp->scale_tx == SCALE_ORIGINAL ? orig_w : 1);
    double th = (double)(pp->scale_ty == SCALE_INPUT ? in_h :
                         pp->scale_ty == SCALE_VIEWPORT ? viewport_h :
                         pp->scale_ty == SCALE_ORIGINAL ? orig_h : 1);
    double wf = pp->scale_tx == SCALE_ABSOLUTE ? pp->scale_x : tw * pp->scale_x;
    double hf = pp->scale_ty == SCALE_ABSOLUTE ? pp->scale_y : th * pp->scale_y;
    int w = (int)(wf + 0.5);
    int h = (int)(hf + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > 8192) w = 8192;
    if (h > 8192) h = 8192;
    *out_w = w;
    *out_h = h;
}

/* Find the street lamp's warm glass in the logical framebuffer.  The lamp
 * head is a bright cream color; scanning from the bottom of the screen picks
 * the foreground street lamp ahead of lit building windows above it. */
static bool find_street_lamp(const uint8_t *rgba, int w, int h,
                             float *out_u, float *out_v) {
    int seed_x = -1, seed_y = -1;
    for (int y = 0; y < h && seed_x < 0; y++) {
        const uint8_t *row = rgba + (size_t)y * (size_t)w * 4u;
        for (int x = 0; x < w; x++) {
            int r = row[x * 4 + 0];
            int g = row[x * 4 + 1];
            int b = row[x * 4 + 2];
            if (abs(r - 247) <= 8 && abs(g - 239) <= 8 && abs(b - 189) <= 8) {
                seed_x = x;
                seed_y = y;
                break;
            }
        }
    }
    if (seed_x < 0) return false;

    int y0 = seed_y - 6; if (y0 < 0) y0 = 0;
    int y1 = seed_y + 6; if (y1 >= h) y1 = h - 1;
    int x0 = seed_x - 6; if (x0 < 0) x0 = 0;
    int x1 = seed_x + 6; if (x1 >= w) x1 = w - 1;
    int sx = 0, sy = 0, n = 0;
    for (int y = y0; y <= y1; y++) {
        const uint8_t *row = rgba + (size_t)y * (size_t)w * 4u;
        for (int x = x0; x <= x1; x++) {
            int r = row[x * 4 + 0];
            int g = row[x * 4 + 1];
            int b = row[x * 4 + 2];
            if (abs(r - 247) <= 8 && abs(g - 239) <= 8 && abs(b - 189) <= 8) {
                sx += x;
                sy += y;
                n++;
            }
        }
    }
    if (n < 2) return false;

    *out_u = ((float)sx / (float)n + 0.5f) / (float)w;
    *out_v = ((float)sy / (float)n + 0.5f) / (float)h;
    return true;
}

bool shader_gl_render(const uint8_t *framebuffer, int fb_width,
                      int active_x, int active_y, int active_w, int active_h,
                      const SDL_Rect *dest, float scroll_x, float scroll_y) {
    if (!shader_gl_active() || !framebuffer || !s_window || !s_renderer ||
        !dest || dest->w <= 0 || dest->h <= 0)
        return false;
    if (active_w <= 0 || active_h <= 0 || active_x < 0 || active_y < 0 ||
        active_x + active_w > fb_width)
        return false;

    int out_w = 0, out_h = 0, gl_w = 0, gl_h = 0;
    SDL_GetRendererOutputSize(s_renderer, &out_w, &out_h);
    SDL_GL_GetDrawableSize(s_window, &gl_w, &gl_h);
    if (out_w <= 0 || out_h <= 0 || gl_w <= 0 || gl_h <= 0) return false;
    float sx = (float)gl_w / (float)out_w;
    float sy = (float)gl_h / (float)out_h;
    int dw = (int)((float)dest->w * sx + 0.5f);
    int dh = (int)((float)dest->h * sy + 0.5f);
    int dx = (int)((float)dest->x * sx + 0.5f);
    int dy = gl_h - (int)(((float)dest->y + (float)dest->h) * sy + 0.5f);
    if (dw <= 0 || dh <= 0) return false;

    /* The PPU outputs its native picture at 2x (horizontal and vertical pixel
     * doubling). Shader pipelines work on the logical SNES resolution so
     * neighbour taps and ScaleFX pixel grids remain 1 texel per SNES pixel. */
    int logical_w = (active_w + 1) / 2;
    int logical_h = (active_h + 1) / 2;
    if (logical_w <= 0 || logical_h <= 0) return false;

    size_t need = (size_t)logical_w * (size_t)logical_h * 4u;
    if (need > s_convert_cap) {
        uint8_t *nb = (uint8_t *)realloc(s_convert_buf, need);
        if (!nb) return false;
        s_convert_buf = nb;
        s_convert_cap = need;
    }
    for (int y = 0; y < logical_h; y++) {
        int syi = active_y + (logical_h - 1 - y) * 2;
        if (syi >= active_y + active_h) syi = active_y + active_h - 1;
        const uint8_t *src = framebuffer +
            ((size_t)syi * (size_t)fb_width + (size_t)active_x) * 4u;
        uint8_t *dst = s_convert_buf + (size_t)y * (size_t)logical_w * 4u;
        for (int x = 0; x < logical_w; x++) {
            int sxi = x * 2;
            if (sxi >= active_w) sxi = active_w - 1;
            const uint8_t *p = src + (size_t)sxi * 4u;
            dst[x * 4 + 0] = p[3];
            dst[x * 4 + 1] = p[2];
            dst[x * 4 + 2] = p[1];
            dst[x * 4 + 3] = 255;
        }
    }

    GlSaved saved;
    save_gl_state(&saved);
    p_glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    p_glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);

    bool ok = false;
    bool use_pipe = s_active && s_npasses > 0 && s_pass[0].program != 0;
    bool hdr = s_hdr_enabled;
    bool weather = s_weather_enabled;
    float lamp_u = 0.0f, lamp_v = 0.0f;
    int lamp_on = 0;
    if (weather && find_street_lamp(s_convert_buf, logical_w, logical_h,
                                    &lamp_u, &lamp_v))
        lamp_on = 1;
    if (ensure_src_texture(logical_w, logical_h)) {
        p_glActiveTexture(GL_TEXTURE0);
        p_glBindTexture(GL_TEXTURE_2D, s_src_tex);
        GLint fmode = s_linear_filter ? GL_LINEAR : GL_NEAREST;
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, fmode);
        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, fmode);
        p_glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, logical_w, logical_h,
                          GL_RGBA, GL_UNSIGNED_BYTE, s_convert_buf);

        p_glDisable(GL_BLEND);
        p_glDisable(GL_DEPTH_TEST);
        p_glDisable(GL_CULL_FACE);
        p_glDisable(GL_SCISSOR_TEST);

        int final_tex = 0;
        int final_w = logical_w, final_h = logical_h;
        bool final_is_pipe = false;
        if (use_pipe) {
            int prev_tex = s_src_tex;
            int prev_w = logical_w, prev_h = logical_h;
            int completed = 0;
            for (int i = 0; i < s_npasses; i++) {
                PassProgram *pp = &s_pass[i];
                pp->in_w = prev_w;
                pp->in_h = prev_h;
                int ow = 0, oh = 0;
                pass_output_size(pp, logical_w, logical_h, prev_w, prev_h,
                                 dw, dh, &ow, &oh);
                if (!ensure_pass_fbo(pp, ow, oh)) break;
                p_glBindFramebuffer(GL_FRAMEBUFFER, pp->fbo);
                p_glViewport(0, 0, ow, oh);
                p_glUseProgram(pp->program);
                if (pp->u_tex >= 0) p_glUniform1i(pp->u_tex, 0);
                if (pp->u_mvp >= 0) {
                    static const GLfloat ident[16] = {
                        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
                    };
                    p_glUniformMatrix4fv(pp->u_mvp, 1, GL_FALSE, ident);
                }
                if (pp->u_outsize >= 0)
                    p_glUniform2f(pp->u_outsize, (float)dw, (float)dh);
                if (pp->u_texsize >= 0)
                    p_glUniform2f(pp->u_texsize, (float)prev_w, (float)prev_h);
                if (pp->u_insize >= 0)
                    p_glUniform2f(pp->u_insize, (float)prev_w, (float)prev_h);
                if (pp->u_framecount >= 0)
                    p_glUniform1i(pp->u_framecount, (GLint)s_frame_count);
                if (pp->u_framedir >= 0) p_glUniform1i(pp->u_framedir, 1);
                if (pp->u_frametime >= 0)
                    p_glUniform1f(pp->u_frametime, (float)s_frame_count / 60.0f);
                for (int k = 0; k < pp->nparams; k++)
                    if (pp->params[k].loc >= 0)
                        p_glUniform1f(pp->params[k].loc, pp->params[k].value);

                GLint mode = pp->linear ? GL_LINEAR : GL_NEAREST;
                p_glActiveTexture(GL_TEXTURE0);
                p_glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
                p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
                int unit = 1;
                for (int k = 0; k < pp->nbindings && unit < MAX_TEX_UNITS; k++) {
                    SamplerBinding *b = &pp->bindings[k];
                    int btex = s_src_tex, btw = logical_w, bth = logical_h;
                    int biw = logical_w, bih = logical_h;
                    if (b->kind == 1) {
                        if (b->pass_index < 0 || b->pass_index >= i) continue;
                        PassProgram *sp = &s_pass[b->pass_index];
                        btex = (int)sp->tex;
                        btw = sp->out_w; bth = sp->out_h;
                        biw = sp->in_w; bih = sp->in_h;
                    }
                    if (!btex) continue;
                    if (b->loc >= 0) {
                        p_glActiveTexture(GL_TEXTURE0 + (GLenum)unit);
                        p_glBindTexture(GL_TEXTURE_2D, (GLuint)btex);
                        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mode);
                        p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mode);
                        p_glUniform1i(b->loc, unit);
                        unit++;
                    }
                    if (b->texsize_loc >= 0)
                        p_glUniform2f(b->texsize_loc, (float)btw, (float)bth);
                    if (b->insize_loc >= 0)
                        p_glUniform2f(b->insize_loc, (float)biw, (float)bih);
                }
                p_glEnableVertexAttribArray(0);
                p_glEnableVertexAttribArray(1);
                p_glEnableVertexAttribArray(2);
                p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, s_quad_pos);
                p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, s_quad_uv);
                p_glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 0, s_quad_col);
                p_glDrawArrays(GL_TRIANGLES, 0, 6);
                p_glDisableVertexAttribArray(2);
                prev_tex = (int)pp->tex;
                prev_w = pp->out_w;
                prev_h = pp->out_h;
                completed = i + 1;
            }
            if (completed == s_npasses) {
                final_tex = prev_tex;
                final_w = prev_w;
                final_h = prev_h;
                final_is_pipe = true;
            }
        } else {
            final_tex = (int)s_src_tex;
        }

        if (final_tex) {
            p_glBindFramebuffer(GL_FRAMEBUFFER, 0);
            p_glViewport(dx, dy, dw, dh);
            p_glUseProgram(s_blit_program);
            if (s_blit_tex >= 0) p_glUniform1i(s_blit_tex, 0);
            if (s_blit_hdr >= 0) p_glUniform1i(s_blit_hdr, hdr ? 1 : 0);
            if (s_blit_weather >= 0)
                p_glUniform1i(s_blit_weather, weather ? 1 : 0);
            if (s_blit_sharpen >= 0)
                p_glUniform1f(s_blit_sharpen,
                              s_sharpen_enabled ? (float)s_sharpen_level / 100.0f : 0.0f);
            if (s_blit_texel >= 0 && final_w > 0 && final_h > 0)
                p_glUniform2f(s_blit_texel, 1.0f / (float)final_w,
                              1.0f / (float)final_h);
            if (s_blit_lamp_on >= 0)
                p_glUniform1i(s_blit_lamp_on, lamp_on);
            if (s_blit_lamp_pos >= 0)
                p_glUniform2f(s_blit_lamp_pos, lamp_u, lamp_v);
            if (s_blit_logical >= 0)
                p_glUniform2f(s_blit_logical, (float)logical_w,
                              (float)logical_h);
            if (s_blit_time >= 0)
                p_glUniform1f(s_blit_time, (float)s_frame_count / 60.0f);
            if (s_blit_scroll >= 0)
                p_glUniform2f(s_blit_scroll, scroll_x, scroll_y);
            p_glActiveTexture(GL_TEXTURE0);
            p_glBindTexture(GL_TEXTURE_2D, (GLuint)final_tex);
            GLint fm = final_is_pipe ? GL_LINEAR :
                       (s_linear_filter ? GL_LINEAR : GL_NEAREST);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, fm);
            p_glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, fm);
            p_glEnableVertexAttribArray(0);
            p_glEnableVertexAttribArray(1);
            p_glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, s_quad_pos);
            p_glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 0, s_quad_uv);
            p_glDrawArrays(GL_TRIANGLES, 0, 6);
            ok = true;
            s_frame_count++;
        }
    }
    p_glDisableVertexAttribArray(0);
    p_glDisableVertexAttribArray(1);
    p_glDisableVertexAttribArray(2);
    restore_gl_state(&saved);
    return ok;
}
