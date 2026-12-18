// refrun.c - DEPRECATED (emulated genuine-CPU reference harness).
// Headless deterministic runner for the Shadowrun SNES Phase 0 audit.
// Links against the vendored LakeSnes core (third_party/lakesnes) with two
// local trace hooks added (see tools/patches/lakesnes-trace-hooks.patch).
// Historical reference/analysis tooling only; the supported target is the
// strict native build (tools/phase9_native.sh -> build/srrun_native).

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdint.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/types.h>

#include "snes.h"

// Hooks defined in the locally patched LakeSnes core.
extern void (*cpu_trace_hook)(Cpu* cpu);
extern void (*snes_write_hook)(Snes* snes, uint32_t adr, uint8_t val);
extern void (*spc_trace_hook)(Spc* spc);

#pragma pack(push, 1)
typedef struct TraceRec {
  uint32_t frame;
  uint32_t addr;    // bank<<16 | pc
  uint16_t a, x, y, sp, dp;
  uint8_t db;
  uint8_t flags;    // bit0 c,1 z,2 v,3 n,4 i,5 d,6 xf,7 mf
  uint8_t opcode;
  uint8_t misc;     // bit0 e, bit1 intWanted
  uint64_t cycles;
} TraceRec;

typedef struct WriteRec {
  uint32_t frame;
  uint32_t addr;    // full 24-bit address
  uint8_t val;
  uint8_t pad[3];
  uint64_t cycles;
} WriteRec;

typedef struct FileHeader {
  char magic[8];
  uint32_t version;
  uint32_t recSize;
} FileHeader;

// Per-ROM-offset extended coverage record (16 bytes, little-endian).
typedef struct CovExt {
  uint32_t firstFrame;
  uint32_t hits;
  uint8_t flagsOr;    // OR of flags bytes seen at this instruction start
  uint8_t flagsAnd;   // AND of flags bytes (flagsOr==flagsAnd => consistent)
  uint8_t miscOr;     // bit0 e, bit1 intWanted dispatch
  uint8_t miscAnd;
  uint8_t opcode;     // opcode byte at first hit (from ROM if mapped)
  uint8_t bankFirst;  // CPU bank byte at first hit
  uint16_t pad;
} CovExt;

typedef struct SpcCov {
  uint32_t firstFrame;
  uint32_t hits;
} SpcCov;
#pragma pack(pop)

typedef struct InputEvent {
  uint32_t frame;
  uint16_t mask;
} InputEvent;

typedef struct StateSaveReq {
  uint32_t frame;
  char* path;
} StateSaveReq;

static Snes* g_snes = NULL;
static uint8_t* g_rom = NULL;
static uint32_t g_romSize = 0;

static uint32_t g_frame = 0;            // global frame index of frame being run
static uint64_t g_totalInstr = 0;
static uint32_t* g_covFirst = NULL;     // 0x100000 entries, 0xFFFFFFFF = unseen
static uint32_t* g_covHits = NULL;      // 0x100000 entries
static CovExt* g_covExt = NULL;         // 0x100000 entries
static SpcCov* g_spcCov = NULL;         // 0x10000 entries
static uint32_t* g_wramHits = NULL;     // 0x20000 entries
static uint64_t g_wramInstr = 0;
static uint64_t g_nonRomInstr = 0;
static FILE* g_traceFp = NULL;
static FILE* g_writeFp = NULL;
static bool g_traceActive = false;
static bool g_writeActive = false;
static uint64_t g_traceRecs = 0;
static uint64_t g_writeRecs = 0;
static const char* g_outDir = NULL;

static uint8_t* g_fb = NULL;
static int16_t* g_audio = NULL;

static InputEvent* g_events = NULL;
static int g_eventCount = 0;
static int g_eventNext = 0;
static uint16_t g_curInput = 0;

static void die(const char* msg) {
  fprintf(stderr, "refrun: %s\n", msg);
  exit(1);
}

static void* xmalloc(size_t n) {
  void* p = malloc(n ? n : 1);
  if(p == NULL) die("out of memory");
  return p;
}

static uint8_t* readFileAll(const char* path, uint32_t* sizeOut) {
  FILE* f = fopen(path, "rb");
  if(f == NULL) { fprintf(stderr, "refrun: cannot open %s\n", path); return NULL; }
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
  if(f == NULL) { fprintf(stderr, "refrun: cannot create %s\n", path); return; }
  if(size > 0) fwrite(data, 1, size, f);
  fclose(f);
}

// LoROM address -> ROM file offset (mirrors LakeSnes cart_readLorom masking).
static bool mapAddrToRom(uint32_t adr, uint32_t* offOut) {
  uint32_t bank = (adr >> 16) & 0xff;
  uint32_t a = adr & 0xffff;
  bank &= 0x7f;
  if(a >= 0x8000 || bank >= 0x40) {
    uint32_t off = ((bank << 15) | (a & 0x7fff)) & (g_romSize - 1);
    *offOut = off;
    return true;
  }
  return false;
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
static void applyInputForFrame(uint32_t frame) {
  bool changed = false;
  while(g_eventNext < g_eventCount && g_events[g_eventNext].frame <= frame) {
    g_curInput = g_events[g_eventNext].mask;
    g_eventNext++;
    changed = true;
  }
  if(changed || frame == 0) {
    for(int b = 0; b < 12; b++) {
      snes_setButtonState(g_snes, 1, b, (g_curInput >> b) & 1);
    }
  }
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
  if(f == NULL) { fprintf(stderr, "refrun: cannot open script %s\n", path); exit(1); }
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
        fprintf(stderr, "refrun: unknown button '%s' in script\n", tok);
        exit(1);
      }
      mask |= (uint16_t)(1u << bit);
    }
    if(g_eventCount == cap) {
      cap *= 2;
      g_events = realloc(g_events, sizeof(InputEvent) * cap);
      if(g_events == NULL) die("out of memory");
    }
    g_events[g_eventCount].frame = (uint32_t)fr;
    g_events[g_eventCount].mask = mask;
    g_eventCount++;
  }
  fclose(f);
}

static void onCpuTrace(Cpu* cpu) {
  g_totalInstr++;
  uint32_t addr = ((uint32_t)cpu->k << 16) | cpu->pc;
  uint8_t flags = (uint8_t)((cpu->c ? 1 : 0) | (cpu->z ? 2 : 0) | (cpu->v ? 4 : 0) | (cpu->n ? 8 : 0) |
                            (cpu->i ? 16 : 0) | (cpu->d ? 32 : 0) | (cpu->xf ? 64 : 0) | (cpu->mf ? 128 : 0));
  uint8_t misc = (uint8_t)((cpu->e ? 1 : 0) | (cpu->intWanted ? 2 : 0));
  uint32_t off;
  if(mapAddrToRom(addr, &off)) {
    if(g_covFirst[off] == 0xFFFFFFFFu) g_covFirst[off] = g_frame;
    g_covHits[off]++;
    CovExt* e = &g_covExt[off];
    if(e->firstFrame == 0xFFFFFFFFu) {
      e->firstFrame = g_frame;
      e->flagsOr = flags;
      e->flagsAnd = flags;
      e->miscOr = misc;
      e->miscAnd = misc;
      e->opcode = g_rom[off];
      e->bankFirst = cpu->k;
    } else {
      e->flagsOr |= flags;
      e->flagsAnd &= flags;
      e->miscOr |= misc;
      e->miscAnd &= misc;
    }
    e->hits++;
  } else {
    // Track execution outside ROM (WRAM / mirrors / other).
    uint32_t bank = (addr >> 16) & 0xff;
    uint32_t a = addr & 0xffff;
    bool isWram = false;
    uint32_t woff = 0;
    if(bank == 0x7e || bank == 0x7f) { isWram = true; woff = ((bank & 1) << 16) | a; }
    else if((bank < 0x40 || (bank >= 0x80 && bank < 0xc0)) && a < 0x2000) { isWram = true; woff = a; }
    if(isWram) { g_wramHits[woff]++; g_wramInstr++; }
    else g_nonRomInstr++;
  }
  if(g_traceActive && g_traceFp != NULL) {
    TraceRec rec;
    memset(&rec, 0, sizeof(rec));
    rec.frame = g_frame;
    rec.addr = addr;
    rec.a = cpu->a; rec.x = cpu->x; rec.y = cpu->y;
    rec.sp = cpu->sp; rec.dp = cpu->dp;
    rec.db = cpu->db;
    rec.flags = flags;
    uint8_t op = 0xff;
    uint32_t roff;
    if(mapAddrToRom(addr, &roff)) op = g_rom[roff];
    rec.opcode = op;
    rec.misc = misc;
    rec.cycles = g_snes->cycles;
    fwrite(&rec, sizeof(rec), 1, g_traceFp);
    g_traceRecs++;
  }
}

static void onSpcTrace(Spc* spc) {
  uint16_t pc = spc->pc;
  SpcCov* e = &g_spcCov[pc];
  if(e->firstFrame == 0xFFFFFFFFu) e->firstFrame = g_frame;
  e->hits++;
}

static void onBusWrite(Snes* snes, uint32_t adr, uint8_t val) {
  (void)snes;
  if(g_writeActive && g_writeFp != NULL) {
    WriteRec rec;
    memset(&rec, 0, sizeof(rec));
    rec.frame = g_frame;
    rec.addr = adr;
    rec.val = val;
    rec.cycles = g_snes->cycles;
    fwrite(&rec, sizeof(rec), 1, g_writeFp);
    g_writeRecs++;
  }
}

static void dumpFrame(uint32_t frame, const int16_t* audio, int samplesPerFrame) {
  char dir[1024];
  char path[1200];
  snprintf(dir, sizeof(dir), "%s/frame_%05u", g_outDir, frame);
  mkdir(dir, 0755);
  Snes* s = g_snes;

  snprintf(path, sizeof(path), "%s/wram.bin", dir);
  writeFileAll(path, s->ram, 0x20000);

  snprintf(path, sizeof(path), "%s/vram.bin", dir);
  writeFileAll(path, s->ppu->vram, 0x10000);

  snprintf(path, sizeof(path), "%s/cgram.bin", dir);
  writeFileAll(path, s->ppu->cgram, 0x200);

  snprintf(path, sizeof(path), "%s/oam.bin", dir);
  writeFileAll(path, s->ppu->oam, 0x200);

  snprintf(path, sizeof(path), "%s/highoam.bin", dir);
  writeFileAll(path, s->ppu->highOam, 0x20);

  snprintf(path, sizeof(path), "%s/aram.bin", dir);
  writeFileAll(path, s->apu->ram, 0x10000);

  snprintf(path, sizeof(path), "%s/fb.bin", dir);
  writeFileAll(path, g_fb, 512u * 480u * 4u);

  snprintf(path, sizeof(path), "%s/audio.bin", dir);
  writeFileAll(path, audio, (size_t)samplesPerFrame * 2 * sizeof(int16_t));

  if(s->cart->ram != NULL && s->cart->ramSize > 0) {
    snprintf(path, sizeof(path), "%s/sram.bin", dir);
    writeFileAll(path, s->cart->ram, (size_t)s->cart->ramSize);
  }

  int stateSize = snes_saveState(s, NULL);
  uint8_t* state = xmalloc((size_t)stateSize);
  snes_saveState(s, state);
  snprintf(path, sizeof(path), "%s/state.bin", dir);
  writeFileAll(path, state, (size_t)stateSize);
  free(state);
}

static void writeStateFile(const char* path) {
  int stateSize = snes_saveState(g_snes, NULL);
  uint8_t* state = xmalloc((size_t)stateSize);
  snes_saveState(g_snes, state);
  writeFileAll(path, state, (size_t)stateSize);
  free(state);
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
    *list = realloc(*list, sizeof(uint32_t) * (size_t)(*cap));
    if(*list == NULL) die("out of memory");
  }
  (*list)[(*count)++] = frame;
}

static void addStateSave(StateSaveReq** list, int* count, const char* arg) {
  const char* colon = strchr(arg, ':');
  if(colon == NULL) die("--state-save expects FRAME:PATH");
  uint32_t frame = (uint32_t)strtoul(arg, NULL, 10);
  *list = realloc(*list, sizeof(StateSaveReq) * (size_t)(*count + 1));
  if(*list == NULL) die("out of memory");
  (*list)[*count].frame = frame;
  (*list)[*count].path = strdup(colon + 1);
  (*count)++;
}

int main(int argc, char** argv) {
  const char* romPath = NULL;
  const char* outDir = "work/phase0";
  const char* csvPath = NULL;
  const char* covFirstPath = NULL;
  const char* covHitsPath = NULL;
  const char* covExtPath = NULL;
  const char* covWramPath = NULL;
  const char* spcCovPath = NULL;
  const char* tracePath = NULL;
  const char* writesPath = NULL;
  const char* scriptPath = NULL;
  const char* stateLoadPath = NULL;
  uint32_t frames = 300;
  uint32_t frameOffset = 0;
  uint32_t traceStart = 0, traceFrames = 0;
  uint32_t writeStart = 0, writeFrames = 0;
  int samplesPerFrame = 800;
  uint32_t* dumpFrames = NULL;
  int dumpFrameCount = 0, dumpFrameCap = 0;
  StateSaveReq* stateSaves = NULL;
  int stateSaveCount = 0;

  for(int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if(strcmp(a, "--rom") == 0 && i + 1 < argc) romPath = argv[++i];
    else if(strcmp(a, "--out") == 0 && i + 1 < argc) outDir = argv[++i];
    else if(strcmp(a, "--frames") == 0 && i + 1 < argc) frames = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--frame-offset") == 0 && i + 1 < argc) frameOffset = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--csv") == 0 && i + 1 < argc) csvPath = argv[++i];
    else if(strcmp(a, "--cov-first") == 0 && i + 1 < argc) covFirstPath = argv[++i];
    else if(strcmp(a, "--cov-hits") == 0 && i + 1 < argc) covHitsPath = argv[++i];
    else if(strcmp(a, "--cov-ext") == 0 && i + 1 < argc) covExtPath = argv[++i];
    else if(strcmp(a, "--cov-wram") == 0 && i + 1 < argc) covWramPath = argv[++i];
    else if(strcmp(a, "--spc-cov") == 0 && i + 1 < argc) spcCovPath = argv[++i];
    else if(strcmp(a, "--trace") == 0 && i + 1 < argc) tracePath = argv[++i];
    else if(strcmp(a, "--trace-start") == 0 && i + 1 < argc) traceStart = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--trace-frames") == 0 && i + 1 < argc) traceFrames = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--writes") == 0 && i + 1 < argc) writesPath = argv[++i];
    else if(strcmp(a, "--writes-start") == 0 && i + 1 < argc) writeStart = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--writes-frames") == 0 && i + 1 < argc) writeFrames = (uint32_t)strtoul(argv[++i], NULL, 0);
    else if(strcmp(a, "--script") == 0 && i + 1 < argc) scriptPath = argv[++i];
    else if(strcmp(a, "--state-load") == 0 && i + 1 < argc) stateLoadPath = argv[++i];
    else if(strcmp(a, "--samples") == 0 && i + 1 < argc) samplesPerFrame = atoi(argv[++i]);
    else if(strcmp(a, "--state-save") == 0 && i + 1 < argc) addStateSave(&stateSaves, &stateSaveCount, argv[++i]);
    else if(strcmp(a, "--dump-frames") == 0 && i + 1 < argc) {
      char* copy = strdup(argv[++i]);
      char* tok = strtok(copy, ",");
      while(tok != NULL) {
        addDumpFrame(&dumpFrames, &dumpFrameCount, &dumpFrameCap, (uint32_t)strtoul(tok, NULL, 0));
        tok = strtok(NULL, ",");
      }
      free(copy);
    } else {
      fprintf(stderr, "refrun: unknown or incomplete option '%s'\n", a);
      return 1;
    }
  }
  if(romPath == NULL) {
    fprintf(stderr, "usage: refrun --rom ROM [options]\n");
    return 1;
  }
  if(samplesPerFrame <= 0) die("--samples must be positive");
  mkdir(outDir, 0755);
  g_outDir = outDir;

  char csvBuf[1200], covFirstBuf[1200], covHitsBuf[1200], covExtBuf[1200], covWramBuf[1200], spcCovBuf[1200];
  if(csvPath == NULL) { snprintf(csvBuf, sizeof(csvBuf), "%s/frames.csv", outDir); csvPath = csvBuf; }
  if(covFirstPath == NULL) { snprintf(covFirstBuf, sizeof(covFirstBuf), "%s/coverage_first.bin", outDir); covFirstPath = covFirstBuf; }
  if(covHitsPath == NULL) { snprintf(covHitsBuf, sizeof(covHitsBuf), "%s/coverage_hits.bin", outDir); covHitsPath = covHitsBuf; }
  if(covExtPath == NULL) { snprintf(covExtBuf, sizeof(covExtBuf), "%s/coverage_ext.bin", outDir); covExtPath = covExtBuf; }
  if(covWramPath == NULL) { snprintf(covWramBuf, sizeof(covWramBuf), "%s/coverage_wram.bin", outDir); covWramPath = covWramBuf; }
  if(spcCovPath == NULL) { snprintf(spcCovBuf, sizeof(spcCovBuf), "%s/spc_coverage.bin", outDir); spcCovPath = spcCovBuf; }

  uint32_t romRead = 0;
  g_rom = readFileAll(romPath, &romRead);
  if(g_rom == NULL) return 1;
  g_romSize = romRead;
  if(g_romSize < 0x8000 || (g_romSize & (g_romSize - 1)) != 0) {
    fprintf(stderr, "refrun: ROM size 0x%x is not a power of two >= 0x8000\n", g_romSize);
    return 1;
  }

  g_covFirst = xmalloc(sizeof(uint32_t) * 0x100000);
  g_covHits = xmalloc(sizeof(uint32_t) * 0x100000);
  for(uint32_t i = 0; i < 0x100000; i++) { g_covFirst[i] = 0xFFFFFFFFu; g_covHits[i] = 0; }
  g_covExt = xmalloc(sizeof(CovExt) * 0x100000);
  for(uint32_t i = 0; i < 0x100000; i++) {
    memset(&g_covExt[i], 0, sizeof(CovExt));
    g_covExt[i].firstFrame = 0xFFFFFFFFu;
  }
  g_spcCov = xmalloc(sizeof(SpcCov) * 0x10000);
  for(uint32_t i = 0; i < 0x10000; i++) {
    g_spcCov[i].firstFrame = 0xFFFFFFFFu;
    g_spcCov[i].hits = 0;
  }
  g_wramHits = xmalloc(sizeof(uint32_t) * 0x20000);
  memset(g_wramHits, 0, sizeof(uint32_t) * 0x20000);

  g_snes = snes_init();
  if(!snes_loadRom(g_snes, g_rom, (int)g_romSize)) die("snes_loadRom failed");
  snes_reset(g_snes, true);

  cpu_trace_hook = onCpuTrace;
  snes_write_hook = onBusWrite;
  spc_trace_hook = onSpcTrace;

  g_fb = xmalloc(512u * 480u * 4u);
  memset(g_fb, 0, 512u * 480u * 4u);
  g_audio = xmalloc((size_t)samplesPerFrame * 2 * sizeof(int16_t));
  memset(g_audio, 0, (size_t)samplesPerFrame * 2 * sizeof(int16_t));

  if(scriptPath != NULL) loadInputScript(scriptPath);

  if(stateLoadPath != NULL) {
    uint32_t stateSize = 0;
    uint8_t* stateData = readFileAll(stateLoadPath, &stateSize);
    if(stateData == NULL) return 1;
    if(!snes_loadState(g_snes, stateData, (int)stateSize)) die("snes_loadState failed");
    free(stateData);
    // LakeSnes keeps the memory access-time table in a global derived from fastMem; it is
    // not part of the save state, so rebuild it to avoid a small per-frame cycle drift.
    snes_rebuildAccessTime(g_snes);
    fprintf(stderr, "refrun: loaded state %s (%u bytes)\n", stateLoadPath, stateSize);
    if(getenv("REFRUN_DUMP_LOADED_STATE") != NULL) {
      writeStateFile(getenv("REFRUN_DUMP_LOADED_STATE"));
    }
  }

  FILE* csvFp = fopen(csvPath, "w");
  if(csvFp == NULL) die("cannot create csv file");
  fprintf(csvFp, "frame,cycles,wram,vram,cgram,oam,aram,fb,audio,sram\n");

  if(tracePath != NULL) {
    g_traceFp = fopen(tracePath, "wb");
    if(g_traceFp == NULL) die("cannot create trace file");
    FileHeader h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "SRTRACE1", 8);
    h.version = 1;
    h.recSize = (uint32_t)sizeof(TraceRec);
    fwrite(&h, sizeof(h), 1, g_traceFp);
  }
  if(writesPath != NULL) {
    g_writeFp = fopen(writesPath, "wb");
    if(g_writeFp == NULL) die("cannot create writes file");
    FileHeader h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "SRWRITE1", 8);
    h.version = 1;
    h.recSize = (uint32_t)sizeof(WriteRec);
    fwrite(&h, sizeof(h), 1, g_writeFp);
  }

  if(tracePath != NULL && traceFrames == 0) traceFrames = frames;
  if(writesPath != NULL && writeFrames == 0) writeFrames = frames;

  for(uint32_t i = 0; i < frames; i++) {
    uint32_t gf = frameOffset + i;
    g_frame = gf;
    applyInputForFrame(gf);
    g_traceActive = (g_traceFp != NULL) && (gf >= traceStart) && (gf < traceStart + traceFrames);
    g_writeActive = (g_writeFp != NULL) && (gf >= writeStart) && (gf < writeStart + writeFrames);
    snes_runFrame(g_snes);
    snes_setSamples(g_snes, g_audio, samplesPerFrame);
    snes_setPixels(g_snes, g_fb);

    Snes* s = g_snes;
    uint64_t hw = hashRegion(s->ram, 0x20000);
    uint64_t hv = hashRegion(s->ppu->vram, 0x10000);
    uint64_t hc = hashRegion(s->ppu->cgram, 0x200);
    uint64_t ho = hashRegion(s->ppu->oam, 0x200);
    uint64_t ha = hashRegion(s->apu->ram, 0x10000);
    uint64_t hf = hashRegion(g_fb, 512u * 480u * 4u);
    uint64_t hau = hashRegion(g_audio, (size_t)samplesPerFrame * 2 * sizeof(int16_t));
    uint64_t hs = (s->cart->ram != NULL && s->cart->ramSize > 0)
                    ? hashRegion(s->cart->ram, (size_t)s->cart->ramSize) : 0;
    fprintf(csvFp, "%u,%llu,%016llx,%016llx,%016llx,%016llx,%016llx,%016llx,%016llx,%016llx\n",
            gf, (unsigned long long)s->cycles,
            (unsigned long long)hw, (unsigned long long)hv, (unsigned long long)hc,
            (unsigned long long)ho, (unsigned long long)ha, (unsigned long long)hf,
            (unsigned long long)hau, (unsigned long long)hs);

    if(frameInList(dumpFrames, dumpFrameCount, gf)) {
      dumpFrame(gf, g_audio, samplesPerFrame);
    }
    for(int k = 0; k < stateSaveCount; k++) {
      if(stateSaves[k].frame == gf) writeStateFile(stateSaves[k].path);
    }
  }
  fclose(csvFp);
  if(g_traceFp != NULL) fclose(g_traceFp);
  if(g_writeFp != NULL) fclose(g_writeFp);

  writeFileAll(covFirstPath, g_covFirst, sizeof(uint32_t) * 0x100000);
  writeFileAll(covHitsPath, g_covHits, sizeof(uint32_t) * 0x100000);
  writeFileAll(covExtPath, g_covExt, sizeof(CovExt) * 0x100000);
  writeFileAll(covWramPath, g_wramHits, sizeof(uint32_t) * 0x20000);
  writeFileAll(spcCovPath, g_spcCov, sizeof(SpcCov) * 0x10000);

  uint64_t uniqueOffsets = 0;
  uint32_t bankCounts[32];
  memset(bankCounts, 0, sizeof(bankCounts));
  for(uint32_t off = 0; off < 0x100000; off++) {
    if(g_covFirst[off] != 0xFFFFFFFFu) {
      uniqueOffsets++;
      bankCounts[(off >> 15) & 31]++;
    }
  }
  uint64_t wramUnique = 0;
  for(uint32_t i = 0; i < 0x20000; i++) {
    if(g_wramHits[i] != 0) wramUnique++;
  }
  uint64_t spcUnique = 0;
  for(uint32_t i = 0; i < 0x10000; i++) {
    if(g_spcCov[i].firstFrame != 0xFFFFFFFFu) spcUnique++;
  }
  printf("frames=%u totalInstr=%llu uniqueExecutedOffsets=%llu traceRecs=%llu writeRecs=%llu\n",
         frames, (unsigned long long)g_totalInstr, (unsigned long long)uniqueOffsets,
         (unsigned long long)g_traceRecs, (unsigned long long)g_writeRecs);
  printf("wramExecInstr=%llu wramUniqueOffsets=%llu otherNonRomInstr=%llu spcUniqueOffsets=%llu\n",
         (unsigned long long)g_wramInstr, (unsigned long long)wramUnique,
         (unsigned long long)g_nonRomInstr, (unsigned long long)spcUnique);
  printf("executed instruction-start offsets per 32KiB LoROM bank:\n");
  for(int b = 0; b < 32; b++) {
    if(bankCounts[b] > 0) {
      printf("  bank %02d (file 0x%06x-0x%06x): %u offsets\n",
             b, b << 15, (b << 15) + 0x7fff, bankCounts[b]);
    }
  }
  return 0;
}

