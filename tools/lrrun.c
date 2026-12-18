// lrrun.c - DEPRECATED (emulated reference harness).
// Headless libretro runner for an accuracy-focused SNES reference core.
// Used by the Shadowrun decomp project to cross-check the LakeSnes-based harness
// during early phase verification. Historical reference tooling only; the
// supported target is the strict native build (tools/phase9_native.sh).
//
// The core must be a libretro shared object (e.g. libretro bsnes). We dynamically load
// it, run frames with deterministic inputs, hash WRAM/SRAM/video/audio, and dump frames
// and states for comparison.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <dlfcn.h>

#include "libretro.h"

typedef struct InputEvent {
  uint32_t frame;
  uint16_t mask;
} InputEvent;

typedef struct StateSaveReq {
  uint32_t frame;
  char* path;
} StateSaveReq;

static char g_systemDir[1024] = ".";
static char g_saveDir[1024] = ".";
static enum retro_pixel_format g_pixelFormat = RETRO_PIXEL_FORMAT_0RGB1555;
static uint16_t g_input = 0;
static uint32_t g_frame = 0;
static const char* g_outDir = ".";

static uint8_t* g_rgba = NULL;
static size_t g_rgbaCap = 0;
static unsigned g_videoW = 0, g_videoH = 0;
static bool g_videoValid = false;

static int16_t* g_audio = NULL;
static size_t g_audioCount = 0; // number of int16 samples (stereo pairs x2)
static size_t g_audioCap = 0;

static InputEvent* g_events = NULL;
static int g_eventCount = 0;
static int g_eventNext = 0;

static void die(const char* msg) {
  fprintf(stderr, "lrrun: %s\n", msg);
  exit(1);
}

static void* xmalloc(size_t n) {
  void* p = malloc(n ? n : 1);
  if(p == NULL) die("out of memory");
  return p;
}

static void* xrealloc(void* p, size_t n) {
  void* q = realloc(p, n ? n : 1);
  if(q == NULL) die("out of memory");
  return q;
}

static uint8_t* readFileAll(const char* path, uint32_t* sizeOut) {
  FILE* f = fopen(path, "rb");
  if(f == NULL) { fprintf(stderr, "lrrun: cannot open %s\n", path); return NULL; }
  fseek(f, 0, SEEK_END);
  long sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if(sz < 0) { fclose(f); return NULL; }
  uint8_t* data = xmalloc((size_t)sz);
  if(sz > 0 && fread(data, 1, (size_t)sz, f) != (size_t)sz) {
    fclose(f); free(data); return NULL;
  }
  fclose(f);
  if(sizeOut != NULL) *sizeOut = (uint32_t)sz;
  return data;
}

static void writeFileAll(const char* path, const void* data, size_t size) {
  FILE* f = fopen(path, "wb");
  if(f == NULL) { fprintf(stderr, "lrrun: cannot create %s\n", path); return; }
  if(size > 0) fwrite(data, 1, size, f);
  fclose(f);
}

static uint64_t fnv1a64(const void* data, size_t len, uint64_t h) {
  const uint8_t* p = (const uint8_t*)data;
  for(size_t i = 0; i < len; i++) {
    h ^= p[i];
    h *= 0x100000001b3ULL;
  }
  return h;
}

static uint64_t hashRegion(const void* data, size_t len) {
  return fnv1a64(data, len, 0xcbf29ce484222325ULL);
}

static int buttonBitFromName(const char* name) {
  static const char* names[12] = {
    "B", "Y", "SELECT", "START", "UP", "DOWN", "LEFT", "RIGHT", "A", "X", "L", "R"
  };
  for(int i = 0; i < 12; i++) {
    if(strcasecmp(name, names[i]) == 0) return i;
  }
  if(strcasecmp(name, "SEL") == 0) return 2;
  return -1;
}

static void loadInputScript(const char* path) {
  FILE* f = fopen(path, "r");
  if(f == NULL) { fprintf(stderr, "lrrun: cannot open script %s\n", path); exit(1); }
  char line[512];
  int cap = 16;
  g_events = xmalloc(sizeof(InputEvent) * cap);
  while(fgets(line, sizeof(line), f) != NULL) {
    char* hash = strchr(line, '#');
    if(hash != NULL) *hash = 0;
    char* tok = strtok(line, " \t\r\n");
    if(tok == NULL) continue;
    char* end = NULL;
    unsigned long fr = strtoul(tok, &end, 10);
    if(end == tok) continue;
    uint16_t mask = 0;
    while((tok = strtok(NULL, " \t\r\n")) != NULL) {
      if(strcmp(tok, "-") == 0) continue;
      int bit = buttonBitFromName(tok);
      if(bit < 0) {
        fprintf(stderr, "lrrun: unknown button '%s' in script\n", tok);
        exit(1);
      }
      mask |= (uint16_t)(1u << bit);
    }
    if(g_eventCount == cap) {
      cap *= 2;
      g_events = xrealloc(g_events, sizeof(InputEvent) * cap);
    }
    g_events[g_eventCount].frame = (uint32_t)fr;
    g_events[g_eventCount].mask = mask;
    g_eventCount++;
  }
  fclose(f);
}

static void applyInputForFrame(uint32_t frame) {
  bool changed = false;
  while(g_eventNext < g_eventCount && g_events[g_eventNext].frame <= frame) {
    g_input = g_events[g_eventNext].mask;
    g_eventNext++;
    changed = true;
  }
  (void)changed;
}
static void logCb(enum retro_log_level level, const char* fmt, ...) {
  (void)level;
  va_list ap;
  va_start(ap, fmt);
  fputs("core: ", stderr);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
}

static const char* coreVariable(const char* key) {
  if(key == NULL) return NULL;
  if(strcmp(key, "bsnes_entropy") == 0) return "None";
  if(strcmp(key, "bsnes_hotfixes") == 0) return "OFF";
  if(strcmp(key, "bsnes_dsp_fast") == 0) return "OFF";
  if(strcmp(key, "bsnes_dsp_cubic") == 0) return "OFF";
  if(strcmp(key, "bsnes_ppu_show_overscan") == 0) return "OFF";
  if(strcmp(key, "bsnes_ppu_no_sprite_limit") == 0) return "OFF";
  if(strcmp(key, "bsnes_ppu_no_vram_blocking") == 0) return "OFF";
  if(strcmp(key, "bsnes_run_ahead_frames") == 0) return "OFF";
  if(strcmp(key, "bsnes_aspect_ratio") == 0) return "8:7";
  if(strcmp(key, "bsnes_mode7_scale") == 0) return "1x";
  return NULL;
}

static bool envCb(unsigned cmd, void* data) {
  switch(cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
      g_pixelFormat = *(const enum retro_pixel_format*)data;
      return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
      *(const char**)data = g_systemDir;
      return true;
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
      *(const char**)data = g_saveDir;
      return true;
    case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
      struct retro_log_callback* cb = (struct retro_log_callback*)data;
      cb->log = logCb;
      return true;
    }
    case RETRO_ENVIRONMENT_SET_VARIABLES:
      return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
      struct retro_variable* v = (struct retro_variable*)data;
      const char* value = coreVariable(v->key);
      v->value = value;
      return value != NULL;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
      *(bool*)data = false;
      return true;
    case RETRO_ENVIRONMENT_GET_CAN_DUPE:
      *(bool*)data = true;
      return true;
    case RETRO_ENVIRONMENT_SET_CONTROLLER_INFO:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
    case RETRO_ENVIRONMENT_SET_SUBSYSTEM_INFO:
    case RETRO_ENVIRONMENT_SET_GEOMETRY:
    case RETRO_ENVIRONMENT_SET_PERFORMANCE_LEVEL:
    case RETRO_ENVIRONMENT_SET_SYSTEM_AV_INFO:
    case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
      return true;
    case RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME:
      *(bool*)data = false;
      return true;
    case RETRO_ENVIRONMENT_GET_LANGUAGE:
      *(unsigned*)data = RETRO_LANGUAGE_ENGLISH;
      return true;
    case RETRO_ENVIRONMENT_GET_FASTFORWARDING:
      *(bool*)data = false;
      return true;
    case RETRO_ENVIRONMENT_GET_TARGET_REFRESH_RATE:
      *(float*)data = 60.0f;
      return true;
    case RETRO_ENVIRONMENT_GET_AUDIO_VIDEO_ENABLE:
      *(int*)data = 3;
      return true;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
      return false;
    case RETRO_ENVIRONMENT_GET_RUMBLE_INTERFACE:
    case RETRO_ENVIRONMENT_GET_VFS_INTERFACE:
      return false;
    default:
      return false;
  }
}

static void audioEnsure(size_t need) {
  if(need > g_audioCap) {
    g_audioCap = need * 2;
    g_audio = xrealloc(g_audio, g_audioCap * sizeof(int16_t));
  }
}

static void audioAppend(const int16_t* data, size_t samples) {
  audioEnsure(g_audioCount + samples);
  memcpy(g_audio + g_audioCount, data, samples * sizeof(int16_t));
  g_audioCount += samples;
}

static void audioSample(int16_t left, int16_t right) {
  int16_t pair[2] = { left, right };
  audioAppend(pair, 2);
}

static size_t audioBatch(const int16_t* data, size_t frames) {
  audioAppend(data, frames * 2);
  return frames;
}

static void videoCb(const void* data, unsigned width, unsigned height, size_t pitch) {
  if(data == NULL) return; // duplicate previous frame
  if(width == 0 || height == 0) return;
  unsigned bpp = 2;
  if(g_pixelFormat == RETRO_PIXEL_FORMAT_XRGB8888) bpp = 4;
  size_t need = (size_t)width * height * 4;
  if(need > g_rgbaCap) {
    g_rgbaCap = need;
    g_rgba = xrealloc(g_rgba, g_rgbaCap);
  }
  const uint8_t* src = (const uint8_t*)data;
  for(unsigned y = 0; y < height; y++) {
    const uint8_t* row = src + (size_t)y * pitch;
    uint8_t* out = g_rgba + (size_t)y * width * 4;
    for(unsigned x = 0; x < width; x++) {
      uint8_t r, g, b;
      if(bpp == 2) {
        uint16_t v;
        memcpy(&v, row + x * 2, 2);
        if(g_pixelFormat == RETRO_PIXEL_FORMAT_RGB565) {
          r = (uint8_t)(((v >> 11) & 0x1f) << 3) | (uint8_t)(((v >> 11) & 0x1f) >> 2);
          g = (uint8_t)(((v >> 5) & 0x3f) << 2) | (uint8_t)(((v >> 5) & 0x3f) >> 4);
          b = (uint8_t)((v & 0x1f) << 3) | (uint8_t)((v & 0x1f) >> 2);
        } else {
          r = (uint8_t)(((v >> 10) & 0x1f) << 3) | (uint8_t)(((v >> 10) & 0x1f) >> 2);
          g = (uint8_t)(((v >> 5) & 0x1f) << 3) | (uint8_t)(((v >> 5) & 0x1f) >> 2);
          b = (uint8_t)((v & 0x1f) << 3) | (uint8_t)((v & 0x1f) >> 2);
        }
      } else {
        r = row[x * 4 + 2];
        g = row[x * 4 + 1];
        b = row[x * 4 + 0];
      }
      out[x * 4 + 0] = r;
      out[x * 4 + 1] = g;
      out[x * 4 + 2] = b;
      out[x * 4 + 3] = 255;
    }
  }
  g_videoW = width;
  g_videoH = height;
  g_videoValid = true;
}

static int16_t inputState(unsigned port, unsigned device, unsigned index, unsigned id) {
  if(port != 0 || device != RETRO_DEVICE_JOYPAD || index != 0 || id > 11) return 0;
  return (g_input >> id) & 1;
}

static void inputPoll(void) {}

typedef struct Core {
  void* lib;
  void (*retro_init)(void);
  void (*retro_deinit)(void);
  unsigned (*retro_api_version)(void);
  void (*retro_get_system_info)(struct retro_system_info*);
  void (*retro_get_system_av_info)(struct retro_system_av_info*);
  void (*retro_set_environment)(retro_environment_t);
  void (*retro_set_video_refresh)(retro_video_refresh_t);
  void (*retro_set_audio_sample)(retro_audio_sample_t);
  void (*retro_set_audio_sample_batch)(retro_audio_sample_batch_t);
  void (*retro_set_input_poll)(retro_input_poll_t);
  void (*retro_set_input_state)(retro_input_state_t);
  bool (*retro_load_game)(const struct retro_game_info*);
  void (*retro_unload_game)(void);
  void (*retro_run)(void);
  void (*retro_reset)(void);
  size_t (*retro_serialize_size)(void);
  bool (*retro_serialize)(void*, size_t);
  bool (*retro_unserialize)(const void*, size_t);
  void* (*retro_get_memory_data)(unsigned);
  size_t (*retro_get_memory_size)(unsigned);
} Core;

static void* coreSym(Core* c, const char* name) {
  void* p = dlsym(c->lib, name);
  if(p == NULL) {
    fprintf(stderr, "lrrun: core missing symbol %s\n", name);
    exit(1);
  }
  return p;
}

static void loadCore(Core* c, const char* path) {
  memset(c, 0, sizeof(*c));
  c->lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if(c->lib == NULL) {
    fprintf(stderr, "lrrun: dlopen failed: %s\n", dlerror());
    exit(1);
  }
  *(void**)&c->retro_init = coreSym(c, "retro_init");
  *(void**)&c->retro_deinit = coreSym(c, "retro_deinit");
  *(void**)&c->retro_api_version = coreSym(c, "retro_api_version");
  *(void**)&c->retro_get_system_info = coreSym(c, "retro_get_system_info");
  *(void**)&c->retro_get_system_av_info = coreSym(c, "retro_get_system_av_info");
  *(void**)&c->retro_set_environment = coreSym(c, "retro_set_environment");
  *(void**)&c->retro_set_video_refresh = coreSym(c, "retro_set_video_refresh");
  *(void**)&c->retro_set_audio_sample = coreSym(c, "retro_set_audio_sample");
  *(void**)&c->retro_set_audio_sample_batch = coreSym(c, "retro_set_audio_sample_batch");
  *(void**)&c->retro_set_input_poll = coreSym(c, "retro_set_input_poll");
  *(void**)&c->retro_set_input_state = coreSym(c, "retro_set_input_state");
  *(void**)&c->retro_load_game = coreSym(c, "retro_load_game");
  *(void**)&c->retro_unload_game = coreSym(c, "retro_unload_game");
  *(void**)&c->retro_run = coreSym(c, "retro_run");
  *(void**)&c->retro_reset = coreSym(c, "retro_reset");
  *(void**)&c->retro_serialize_size = coreSym(c, "retro_serialize_size");
  *(void**)&c->retro_serialize = coreSym(c, "retro_serialize");
  *(void**)&c->retro_unserialize = coreSym(c, "retro_unserialize");
  *(void**)&c->retro_get_memory_data = coreSym(c, "retro_get_memory_data");
  *(void**)&c->retro_get_memory_size = coreSym(c, "retro_get_memory_size");
}

static void writeState(Core* c, const char* path) {
  size_t size = c->retro_serialize_size();
  uint8_t* data = xmalloc(size);
  if(!c->retro_serialize(data, size)) die("retro_serialize failed");
  writeFileAll(path, data, size);
  free(data);
}

static void dumpFrame(Core* c, uint32_t frame, const uint8_t* wram, size_t wramSize,
                      const uint8_t* sram, size_t sramSize) {
  char dir[1024], path[1200];
  snprintf(dir, sizeof(dir), "%s/frame_%05u", g_outDir, frame);
  mkdir(dir, 0755);
  snprintf(path, sizeof(path), "%s/wram.bin", dir);
  writeFileAll(path, wram, wramSize);
  snprintf(path, sizeof(path), "%s/sram.bin", dir);
  writeFileAll(path, sram, sramSize);
  snprintf(path, sizeof(path), "%s/fb.rgba", dir);
  writeFileAll(path, g_rgba, (size_t)g_videoW * g_videoH * 4);
  snprintf(path, sizeof(path), "%s/fb.txt", dir);
  char meta[128];
  int n = snprintf(meta, sizeof(meta), "%u %u\n", g_videoW, g_videoH);
  writeFileAll(path, meta, (size_t)n);
  snprintf(path, sizeof(path), "%s/audio.s16", dir);
  writeFileAll(path, g_audio, g_audioCount * sizeof(int16_t));
  snprintf(path, sizeof(path), "%s/state.bin", dir);
  writeState(c, path);
}

static bool frameInList(const uint32_t* list, int count, uint32_t frame) {
  for(int i = 0; i < count; i++) {
    if(list[i] == frame) return true;
  }
  return false;
}

static void addDumpFrame(uint32_t** list, int* count, int* cap, uint32_t frame) {
  if(*count == *cap) {
    *cap = *cap ? *cap * 2 : 16;
    *list = xrealloc(*list, sizeof(uint32_t) * (size_t)(*cap));
  }
  (*list)[(*count)++] = frame;
}

int main(int argc, char** argv) {
  const char* corePath = "third_party/bsnes-libretro/bsnes_libretro.so";
  const char* romPath = NULL;
  const char* outDir = "work/lrrun";
  const char* csvPath = NULL;
  const char* scriptPath = NULL;
  const char* stateLoadPath = NULL;
  const char* systemDir = NULL;
  const char* saveDir = NULL;
  uint32_t frames = 300;
  uint32_t frameOffset = 0;
  bool zeroInit = true;
  uint32_t* dumpFrames = NULL;
  int dumpFrameCount = 0, dumpFrameCap = 0;
  StateSaveReq stateSave = { 0, NULL };

  for(int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if(strcmp(a, "--core") == 0 && i + 1 < argc) corePath = argv[++i];
    else if(strcmp(a, "--rom") == 0 && i + 1 < argc) romPath = argv[++i];
    else if(strcmp(a, "--out") == 0 && i + 1 < argc) outDir = argv[++i];
    else if(strcmp(a, "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--frame-offset") == 0 && i + 1 < argc) frameOffset = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--csv") == 0 && i + 1 < argc) csvPath = argv[++i];
    else if(strcmp(a, "--script") == 0 && i + 1 < argc) scriptPath = argv[++i];
    else if(strcmp(a, "--state-load") == 0 && i + 1 < argc) stateLoadPath = argv[++i];
    else if(strcmp(a, "--system-dir") == 0 && i + 1 < argc) systemDir = argv[++i];
    else if(strcmp(a, "--save-dir") == 0 && i + 1 < argc) saveDir = argv[++i];
    else if(strcmp(a, "--no-zero-init") == 0) zeroInit = false;
    else if(strcmp(a, "--state-save") == 0 && i + 1 < argc) {
      const char* arg = argv[++i];
      const char* colon = strchr(arg, ':');
      if(colon == NULL) die("--state-save expects FRAME:PATH");
      stateSave.frame = (uint32_t)strtoul(arg, NULL, 10);
      stateSave.path = strdup(colon + 1);
    } else if(strcmp(a, "--dump-frames") == 0 && i + 1 < argc) {
      char* copy = strdup(argv[++i]);
      char* tok = strtok(copy, ",");
      while(tok != NULL) {
        addDumpFrame(&dumpFrames, &dumpFrameCount, &dumpFrameCap, (uint32_t)strtoul(tok, NULL, 0));
        tok = strtok(NULL, ",");
      }
      free(copy);
    } else {
      fprintf(stderr, "lrrun: unknown or incomplete option '%s'\n", a);
      return 1;
    }
  }
  if(romPath == NULL) {
    fprintf(stderr, "usage: lrrun --rom ROM [--core CORE] [--frames N] ...\n");
    return 1;
  }
  mkdir(outDir, 0755);
  g_outDir = outDir;
  char csvBuf[1200], sysBuf[1200], saveBuf[1200];
  if(csvPath == NULL) { snprintf(csvBuf, sizeof(csvBuf), "%s/frames.csv", outDir); csvPath = csvBuf; }
  if(systemDir == NULL) { snprintf(sysBuf, sizeof(sysBuf), "%s/system", outDir); systemDir = sysBuf; }
  if(saveDir == NULL) { snprintf(saveBuf, sizeof(saveBuf), "%s/save", outDir); saveDir = saveBuf; }
  snprintf(g_systemDir, sizeof(g_systemDir), "%s", systemDir);
  snprintf(g_saveDir, sizeof(g_saveDir), "%s", saveDir);
  mkdir(g_systemDir, 0755);
  mkdir(g_saveDir, 0755);

  Core core;
  loadCore(&core, corePath);
  core.retro_set_environment(envCb);
  core.retro_init();
  core.retro_set_video_refresh(videoCb);
  core.retro_set_audio_sample(audioSample);
  core.retro_set_audio_sample_batch(audioBatch);
  core.retro_set_input_poll(inputPoll);
  core.retro_set_input_state(inputState);

  struct retro_system_info sys;
  memset(&sys, 0, sizeof(sys));
  core.retro_get_system_info(&sys);
  printf("core: %s %s (api %u)\n", sys.library_name ? sys.library_name : "?",
         sys.library_version ? sys.library_version : "?", core.retro_api_version());

  uint32_t romSize = 0;
  uint8_t* romData = readFileAll(romPath, &romSize);
  if(romData == NULL) return 1;
  struct retro_game_info info;
  memset(&info, 0, sizeof(info));
  info.path = romPath;
  info.data = romData;
  info.size = romSize;
  info.meta = NULL;
  if(!core.retro_load_game(&info)) die("retro_load_game failed");

  struct retro_system_av_info av;
  memset(&av, 0, sizeof(av));
  core.retro_get_system_av_info(&av);
  printf("av: base %ux%u max %ux%u fps %.6f sample_rate %.0f\n",
         av.geometry.base_width, av.geometry.base_height, av.geometry.max_width,
         av.geometry.max_height, av.timing.fps, av.timing.sample_rate);
  printf("pixel format: %s\n", g_pixelFormat == RETRO_PIXEL_FORMAT_XRGB8888 ? "XRGB8888" :
         (g_pixelFormat == RETRO_PIXEL_FORMAT_RGB565 ? "RGB565" : "0RGB1555"));

  uint8_t* wram = (uint8_t*)core.retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
  size_t wramSize = core.retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
  uint8_t* sram = (uint8_t*)core.retro_get_memory_data(RETRO_MEMORY_SAVE_RAM);
  size_t sramSize = core.retro_get_memory_size(RETRO_MEMORY_SAVE_RAM);
  printf("memory: wram %zu bytes at %p, sram %zu bytes at %p\n", wramSize, (void*)wram, sramSize, (void*)sram);
  if(zeroInit) {
    // bsnes leaves unused WRAM/SRAM at whatever the allocator/entropy hack produced.
    // LakeSnes zero-fills; for cross-core comparison normalize both.
    if(wram) memset(wram, 0, wramSize);
    if(sram) memset(sram, 0, sramSize);
  }

  if(scriptPath != NULL) loadInputScript(scriptPath);

  if(stateLoadPath != NULL) {
    uint32_t stateSize = 0;
    uint8_t* stateData = readFileAll(stateLoadPath, &stateSize);
    if(stateData == NULL) return 1;
    if(!core.retro_unserialize(stateData, stateSize)) die("retro_unserialize failed");
    free(stateData);
    printf("loaded state %s (%u bytes)\n", stateLoadPath, stateSize);
  }
  FILE* csv = fopen(csvPath, "w");
  if(csv == NULL) die("cannot create csv");
  fprintf(csv, "frame,wram,sram,video,audio,video_w,video_h,audio_samples\n");

  for(uint32_t i = 0; i < frames; i++) {
    uint32_t gf = frameOffset + i;
    g_frame = gf;
    applyInputForFrame(gf);
    g_audioCount = 0;
    g_videoValid = false;
    core.retro_run();

    uint64_t hw = wram ? hashRegion(wram, wramSize) : 0;
    uint64_t hs = sram ? hashRegion(sram, sramSize) : 0;
    uint64_t hv = g_videoValid ? hashRegion(g_rgba, (size_t)g_videoW * g_videoH * 4) : 0;
    uint64_t ha = g_audioCount ? hashRegion(g_audio, g_audioCount * sizeof(int16_t)) : 0;
    fprintf(csv, "%u,%016llx,%016llx,%016llx,%016llx,%u,%u,%zu\n",
            gf, (unsigned long long)hw, (unsigned long long)hs, (unsigned long long)hv,
            (unsigned long long)ha, g_videoW, g_videoH, g_audioCount / 2);

    if(frameInList(dumpFrames, dumpFrameCount, gf)) {
      dumpFrame(&core, gf, wram, wramSize, sram, sramSize);
    }
    if(stateSave.path != NULL && stateSave.frame == gf) {
      writeState(&core, stateSave.path);
    }
  }
  fclose(csv);
  printf("lrrun: frames=%u wram=%zu sram=%zu video=%ux%u\n",
         frames, wramSize, sramSize, g_videoW, g_videoH);

  core.retro_unload_game();
  core.retro_deinit();
  dlclose(core.lib);
  free(romData);
  free(g_rgba);
  free(g_audio);
  free(dumpFrames);
  free(stateSave.path);
  return 0;
}

