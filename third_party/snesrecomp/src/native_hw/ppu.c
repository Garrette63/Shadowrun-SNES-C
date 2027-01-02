
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "ppu.h"
#include "snes.h"
#include "statehandler.h"

// array for layer definitions per mode:
//   0-7: mode 0-7; 8: mode 1 + l3prio; 9: mode 7 + extbg

//   0-3; layers 1-4; 4: sprites; 5: nonexistent
static const int layersPerMode[10][12] = {
  {4, 0, 1, 4, 0, 1, 4, 2, 3, 4, 2, 3},
  {4, 0, 1, 4, 0, 1, 4, 2, 4, 2, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5},
  {4, 0, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5},
  {4, 4, 4, 0, 4, 5, 5, 5, 5, 5, 5, 5},
  {2, 4, 0, 1, 4, 0, 1, 4, 4, 2, 5, 5},
  {4, 4, 1, 4, 0, 4, 1, 5, 5, 5, 5, 5}
};

static const int prioritysPerMode[10][12] = {
  {3, 1, 1, 2, 0, 0, 1, 1, 1, 0, 0, 0},
  {3, 1, 1, 2, 0, 0, 1, 1, 0, 0, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5},
  {3, 1, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5},
  {3, 2, 1, 0, 0, 5, 5, 5, 5, 5, 5, 5},
  {1, 3, 1, 1, 2, 0, 0, 1, 0, 0, 5, 5},
  {3, 2, 1, 1, 0, 0, 0, 5, 5, 5, 5, 5}
};

static const int layerCountPerMode[10] = {
  12, 10, 8, 8, 8, 8, 6, 5, 10, 7
};

static const int bitDepthsPerMode[10][4] = {
  {2, 2, 2, 2},
  {4, 4, 2, 5},
  {4, 4, 5, 5},
  {8, 4, 5, 5},
  {8, 2, 5, 5},
  {4, 2, 5, 5},
  {4, 5, 5, 5},
  {8, 5, 5, 5},
  {4, 4, 2, 5},
  {8, 7, 5, 5}
};

static const int spriteSizes[8][2] = {
  {8, 16}, {8, 32}, {8, 64}, {16, 32},
  {16, 64}, {32, 64}, {16, 32}, {16, 32}
};

#define PPU_HOT_INLINE static inline __attribute__((always_inline))

PPU_HOT_INLINE void ppu_handlePixel(Ppu* ppu, int x, int y);
PPU_HOT_INLINE int ppu_getPixel(Ppu* ppu, int x, int y, bool sub, int* r, int* g, int* b);
static uint16_t ppu_getOffsetValue(Ppu* ppu, int col, int row);
PPU_HOT_INLINE int ppu_getPixelForBgLayer(Ppu* ppu, int x, int y, int layer, bool priority);
static uint16_t ppu_getWidePopupRaw(Ppu* ppu, int p, int sx, int sy, int layer);
PPU_HOT_INLINE int ppu_getPixelForWideMapBg(Ppu* ppu, int x, int y, int layer, bool priority);
static void ppu_renderBgLine(Ppu* ppu, int y);
static void ppuWideMapScroll(Ppu* ppu, int layer, int* scrollX, int* scrollY);
static void ppuUpdateWideState(Ppu* ppu, int line);
static int ppu_decodeTilePixel(Ppu* ppu, int layer, uint16_t tile, int x, int y,
                               int bitDepth, bool wideTiles, bool priority);
static void ppu_handleOPT(Ppu* ppu, int layer, int* lx, int* ly);
static void ppu_calculateMode7Starts(Ppu* ppu, int y);
static int ppu_getPixelForMode7(Ppu* ppu, int x, int layer, bool priority);
static bool ppu_getWindowState(Ppu* ppu, int layer, int x);
static void ppu_evaluateSprites(Ppu* ppu, int line);
static uint16_t ppu_getVramRemap(Ppu* ppu);
static void ppuBuildWideHudBarTiles(Ppu* ppu);
static bool ppu_wideHudBarPixelRaw(Ppu* ppu, int x, int y, int layer, uint16_t* out);
static bool ppuPopupOldHide(const Ppu* ppu, int nx, int y);

static void ppu_updateOutputGeometry(Ppu* ppu) {
  ppu->outputWidth = ppu->wideEnabled ? PPU_WIDE_WIDTH : 256;
  ppu->pixelStride = ppu->outputWidth * 8;
}

static uint8_t s_brightnessLut[16][32];
static uint8_t s_layerRank[10][5][4];

Ppu* ppu_init(Snes* snes) {
  static bool lutInit = false;
  if(!lutInit) {
    for(int b = 0; b < 16; b++)
      for(int v = 0; v < 32; v++)
        s_brightnessLut[b][v] = (uint8_t)((((v << 3) | (v >> 2)) * b) / 15);
    memset(s_layerRank, 0xff, sizeof(s_layerRank));
    for(int m = 0; m < 10; m++) {
      for(int i = 0; i < layerCountPerMode[m]; i++) {
        int l = layersPerMode[m][i];
        int p = prioritysPerMode[m][i];
        if(l < 5 && p < 4 && s_layerRank[m][l][p] == 0xff)
          s_layerRank[m][l][p] = (uint8_t)i;
      }
    }
    lutInit = true;
  }
  Ppu* ppu = malloc(sizeof(Ppu));
  ppu->snes = snes;
  ppu->wideMenuUI = false;
  ppu->wideKeepPanelUI = false;
  ppu->widePopupCount = 0;
  for(int i = 0; i < PPU_WIDE_POPUP_MAX; i++) {
    ppu->widePopupX[i] = 0;
    ppu->widePopupY[i] = 0;
    ppu->widePopupW[i] = 0;
    ppu->widePopupH[i] = 0;
    ppu->widePopupDx[i] = 0;
    ppu->widePopupDstX[i] = 0;
    ppu->widePopupDstY[i] = 0;
    ppu->widePopupDstW[i] = 0;
    ppu->widePopupDstH[i] = 0;
    ppu->widePopupFlags[i] = 0;
    ppu->widePopupTextStart[i] = 0;
    ppu->widePopupTextLen[i] = 0;
  }
  for(int i = 0; i < 16; i++) {
    ppu->wideWindowActive[i] = false;
    ppu->wideWindowX[i] = 0;
    ppu->wideWindowY[i] = 0;
    ppu->wideWindowW[i] = 0;
    ppu->wideWindowH[i] = 0;
    ppu->wideWindowPopup[i] = -1;
  }
  memset(ppu->wideHudBarTiles, 0, sizeof(ppu->wideHudBarTiles));
  ppu->wideUiBgValid = false;
  ppu->wideUiBgR = ppu->wideUiBgG = ppu->wideUiBgB = 0;
  ppu->wideWorldMapValid = false;
  ppu->wideEnabled = false;
  ppu->lineWinActive = 0;
  ppu->lineMainBaseMask = ppu->lineMainWinMask = 0;
  ppu->lineSubBaseMask = ppu->lineSubWinMask = 0;
  for(int i = 0; i < 4; i++) {
    ppu->bgTileCache[i].valid = false;
    ppu->bgRowCache[i].valid = false;
    ppu->bgRowCache[i].lastAdrValid = false;
  }
  ppu->wideTileValidMask = 0;
  ppu->bgLineValid = false;
  ppu_updateOutputGeometry(ppu);
  ppu_setPixelOutputFormat(ppu, ppu_pixelOutputFormatBGRX);
  return ppu;
}

void ppu_setWideView(Ppu* ppu, bool enabled) {
  if (!ppu) return;
  ppu->wideEnabled = enabled;
  ppu_updateOutputGeometry(ppu);
}

bool ppu_wideViewEnabled(Ppu* ppu) {
  return ppu && ppu->wideEnabled;
}

void ppu_free(Ppu* ppu) {
  free(ppu);
}

void ppu_reset(Ppu* ppu) {
  memset(ppu->vram, 0, sizeof(ppu->vram));
  ppu->vramPointer = 0;
  ppu->vramIncrementOnHigh = false;
  ppu->vramIncrement = 1;
  ppu->vramRemapMode = 0;
  ppu->vramReadBuffer = 0;
  memset(ppu->cgram, 0, sizeof(ppu->cgram));
  ppu->cgramPointer = 0;
  ppu->cgramSecondWrite = false;
  ppu->cgramBuffer = 0;
  memset(ppu->oam, 0, sizeof(ppu->oam));
  memset(ppu->highOam, 0, sizeof(ppu->highOam));
  ppu->oamAdr = 0;
  ppu->oamAdrWritten = 0;
  ppu->oamInHigh = false;
  ppu->oamInHighWritten = false;
  ppu->oamSecondWrite = false;
  ppu->oamBuffer = 0;
  ppu->objPriority = false;
  ppu->objTileAdr1 = 0;
  ppu->objTileAdr2 = 0;
  ppu->objSize = 0;
  memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
  memset(ppu->objPriorityBuffer, 0, sizeof(ppu->objPriorityBuffer));
  ppu->timeOver = false;
  ppu->rangeOver = false;
  ppu->objInterlace = false;
  for(int i = 0; i < 4; i++) {
    ppu->bgLayer[i].hScroll = 0;
    ppu->bgLayer[i].vScroll = 0;
    ppu->bgLayer[i].tilemapWider = false;
    ppu->bgLayer[i].tilemapHigher = false;
    ppu->bgLayer[i].tilemapAdr = 0;
    ppu->bgLayer[i].tileAdr = 0;
    ppu->bgLayer[i].bigTiles = false;
    ppu->bgLayer[i].mosaicEnabled = false;
  }
  ppu->scrollPrev = 0;
  ppu->scrollPrev2 = 0;
  ppu->mosaicSize = 1;
  ppu->mosaicStartLine = 1;
  for(int i = 0; i < 5; i++) {
    ppu->layer[i].mainScreenEnabled = false;
    ppu->layer[i].subScreenEnabled = false;
    ppu->layer[i].mainScreenWindowed = false;
    ppu->layer[i].subScreenWindowed = false;
  }
  memset(ppu->m7matrix, 0, sizeof(ppu->m7matrix));
  ppu->m7prev = 0;
  ppu->m7largeField = false;
  ppu->m7charFill = false;
  ppu->m7xFlip = false;
  ppu->m7yFlip = false;
  ppu->m7extBg = false;
  ppu->m7startX = 0;
  ppu->m7startY = 0;
  for(int i = 0; i < 6; i++) {
    ppu->windowLayer[i].window1enabled = false;
    ppu->windowLayer[i].window2enabled = false;
    ppu->windowLayer[i].window1inversed = false;
    ppu->windowLayer[i].window2inversed = false;
    ppu->windowLayer[i].maskLogic = 0;
  }
  ppu->window1left = 0;
  ppu->window1right = 0;
  ppu->window2left = 0;
  ppu->window2right = 0;
  ppu->clipMode = 0;
  ppu->preventMathMode = 0;
  ppu->addSubscreen = false;
  ppu->subtractColor = false;
  ppu->halfColor = false;
  memset(ppu->mathEnabled, 0, sizeof(ppu->mathEnabled));
  ppu->fixedColorR = 0;
  ppu->fixedColorG = 0;
  ppu->fixedColorB = 0;
  ppu->forcedBlank = true;
  ppu->brightness = 0;
  ppu->mode = 0;
  ppu->bg3priority = false;
  ppu->evenFrame = false;
  ppu->pseudoHires = false;
  ppu->overscan = false;
  ppu->frameOverscan = false;
  ppu->interlace = false;
  ppu->frameInterlace = false;
  ppu->directColor = false;
  ppu->hCount = 0;
  ppu->vCount = 0;
  ppu->hCountSecond = false;
  ppu->vCountSecond = false;
  ppu->countersLatched = false;
  ppu->ppu1openBus = 0;
  ppu->ppu2openBus = 0;
  memset(ppu->pixelBuffer, 0, sizeof(ppu->pixelBuffer));
  ppu->lineWinActive = 0;
  ppu->lineMainBaseMask = ppu->lineMainWinMask = 0;
  ppu->lineSubBaseMask = ppu->lineSubWinMask = 0;
  ppu->wideTileValidMask = 0;
  ppu->wideUiBgValid = false;
  ppu->wideKeepPanelUI = false;
  ppu->widePopupCount = 0;
  for(int i = 0; i < 16; i++) {
    ppu->wideWindowActive[i] = false;
    ppu->wideWindowX[i] = 0;
    ppu->wideWindowY[i] = 0;
    ppu->wideWindowW[i] = 0;
    ppu->wideWindowH[i] = 0;
    ppu->wideWindowPopup[i] = -1;
  }
  memset(ppu->wideHudBarTiles, 0, sizeof(ppu->wideHudBarTiles));
  ppu->bgLineValid = false;
  for(int i = 0; i < 4; i++) {
    ppu->bgTileCache[i].valid = false;
    ppu->bgRowCache[i].valid = false;
    ppu->bgRowCache[i].lastAdrValid = false;
  }
  ppu_updateOutputGeometry(ppu);
}

void ppu_handleState(Ppu* ppu, StateHandler* sh) {
  sh_handleBools(sh,
    &ppu->vramIncrementOnHigh, &ppu->cgramSecondWrite, &ppu->oamInHigh, &ppu->oamInHighWritten, &ppu->oamSecondWrite,
    &ppu->objPriority, &ppu->timeOver, &ppu->rangeOver, &ppu->objInterlace, &ppu->m7largeField, &ppu->m7charFill,
    &ppu->m7xFlip, &ppu->m7yFlip, &ppu->m7extBg, &ppu->addSubscreen, &ppu->subtractColor, &ppu->halfColor,
    &ppu->mathEnabled[0], &ppu->mathEnabled[1], &ppu->mathEnabled[2], &ppu->mathEnabled[3], &ppu->mathEnabled[4],
    &ppu->mathEnabled[5], &ppu->forcedBlank, &ppu->bg3priority, &ppu->evenFrame, &ppu->pseudoHires, &ppu->overscan,
    &ppu->frameOverscan, &ppu->interlace, &ppu->frameInterlace, &ppu->directColor, &ppu->hCountSecond, &ppu->vCountSecond,
    &ppu->countersLatched, NULL
  );
  sh_handleBytes(sh,
    &ppu->vramRemapMode, &ppu->cgramPointer, &ppu->cgramBuffer, &ppu->oamAdr, &ppu->oamAdrWritten, &ppu->oamBuffer,
    &ppu->objSize, &ppu->scrollPrev, &ppu->scrollPrev2, &ppu->mosaicSize, &ppu->mosaicStartLine, &ppu->m7prev,
    &ppu->window1left, &ppu->window1right, &ppu->window2left, &ppu->window2right, &ppu->clipMode, &ppu->preventMathMode,
    &ppu->fixedColorR, &ppu->fixedColorG, &ppu->fixedColorB, &ppu->brightness, &ppu->mode,
    &ppu->ppu1openBus, &ppu->ppu2openBus, NULL
  );
  sh_handleWords(sh,
    &ppu->vramPointer, &ppu->vramIncrement, &ppu->vramReadBuffer, &ppu->objTileAdr1, &ppu->objTileAdr2,
    &ppu->hCount, &ppu->vCount, NULL
  );
  sh_handleWordsS(sh,
    &ppu->m7matrix[0], &ppu->m7matrix[1], &ppu->m7matrix[2], &ppu->m7matrix[3], &ppu->m7matrix[4], &ppu->m7matrix[5],
    &ppu->m7matrix[6], &ppu->m7matrix[7], NULL
  );
  sh_handleIntsS(sh, &ppu->m7startX, &ppu->m7startY, NULL);
  for(int i = 0; i < 4; i++) {
    sh_handleBools(sh,
      &ppu->bgLayer[i].tilemapWider, &ppu->bgLayer[i].tilemapHigher, &ppu->bgLayer[i].bigTiles,
      &ppu->bgLayer[i].mosaicEnabled, NULL
    );
    sh_handleWords(sh,
      &ppu->bgLayer[i].hScroll, &ppu->bgLayer[i].vScroll, &ppu->bgLayer[i].tilemapAdr, &ppu->bgLayer[i].tileAdr, NULL
    );
  }
  for(int i = 0; i < 5; i++) {
    sh_handleBools(sh,
      &ppu->layer[i].mainScreenEnabled, &ppu->layer[i].subScreenEnabled, &ppu->layer[i].mainScreenWindowed,
      &ppu->layer[i].subScreenWindowed, NULL
    );
  }
  for(int i = 0; i < 6; i++) {
    sh_handleBools(sh,
      &ppu->windowLayer[i].window1enabled, &ppu->windowLayer[i].window1inversed, &ppu->windowLayer[i].window2enabled,
      &ppu->windowLayer[i].window2inversed, NULL
    );
    sh_handleBytes(sh, &ppu->windowLayer[i].maskLogic, NULL);
  }
  sh_handleWordArray(sh, ppu->vram, 0x8000);
  sh_handleWordArray(sh, ppu->cgram, 0x100);
  sh_handleWordArray(sh, ppu->oam, 0x100);
  sh_handleByteArray(sh, ppu->highOam, 0x20);
  sh_handleByteArray(sh, ppu->objPixelBuffer, 256);
  sh_handleByteArray(sh, ppu->objPriorityBuffer, 256);
  if(!sh->saving) {
    ppu->wideTileValidMask = 0;
    ppu->bgLineValid = false;
    ppu->lineWinActive = 0;
    for(int i = 0; i < 4; i++) {
      ppu->bgTileCache[i].valid = false;
      ppu->bgRowCache[i].valid = false;
      ppu->bgRowCache[i].lastAdrValid = false;
    }
  }
}

bool ppu_checkOverscan(Ppu* ppu) {
  // called at (0,225)
  ppu->frameOverscan = ppu->overscan; // set if we have a overscan-frame
  return ppu->frameOverscan;
}

void ppu_handleVblank(Ppu* ppu) {
  // called either right after ppu_checkOverscan at (0,225), or at (0,240)
  if(!ppu->forcedBlank) {
    ppu->oamAdr = ppu->oamAdrWritten;
    ppu->oamInHigh = ppu->oamInHighWritten;
    ppu->oamSecondWrite = false;
  }
  ppu->frameInterlace = ppu->interlace; // set if we have a interlaced frame
}

void ppu_handleFrameStart(Ppu* ppu) {
  // called at (0, 0)
  ppu->mosaicStartLine = 1;
  ppu->rangeOver = false;
  ppu->timeOver = false;
  ppu->evenFrame = !ppu->evenFrame;
}

static void ppu_prepareLineMasks(Ppu* ppu) {
  uint8_t active = 0;
  for(int i = 0; i < 6; i++) {
    if(ppu->windowLayer[i].window1enabled || ppu->windowLayer[i].window2enabled)
      active |= (uint8_t)(1u << i);
  }
  ppu->lineWinActive = active;
  uint8_t mb = 0, mw = 0, sb = 0, sw = 0;
  for(int layer = 0; layer < 5; layer++) {
    bool wOn = (active >> layer) & 1;
    if(ppu->layer[layer].mainScreenEnabled) {
      if(ppu->layer[layer].mainScreenWindowed && wOn) mw |= (uint8_t)(1u << layer);
      else mb |= (uint8_t)(1u << layer);
    }
    if(ppu->layer[layer].subScreenEnabled) {
      if(ppu->layer[layer].subScreenWindowed && wOn) sw |= (uint8_t)(1u << layer);
      else sb |= (uint8_t)(1u << layer);
    }
  }
  ppu->lineMainBaseMask = mb;
  ppu->lineMainWinMask = mw;
  ppu->lineSubBaseMask = sb;
  ppu->lineSubWinMask = sw;
  if(!active) return;
  int width = ppu->outputWidth;
  for(int layer = 0; layer < 6; layer++) {
    if(!((active >> layer) & 1)) continue;
    uint8_t *mask = ppu->lineWinMask[layer];
    memset(mask, 0, sizeof(ppu->lineWinMask[layer]));
    for(int x = 0; x < width; x++) {
      int cx = ppu->wideEnabled ? x - PPU_WIDE_MARGIN : x;
      if(ppu_getWindowState(ppu, layer, cx))
        mask[x >> 3] |= (uint8_t)(1u << (x & 7));
    }
  }
}

void ppu_runLine(Ppu* ppu, int line) {
  // called for lines 1-224/239
  for(int i = 0; i < 4; i++) {
    ppu->bgTileCache[i].valid = false;
    ppu->bgRowCache[i].lastAdrValid = false;
  }
  ppu->wideTileValidMask = 0;
  ppuUpdateWideState(ppu, line);
  ppu_prepareLineMasks(ppu);
  // evaluate sprites
  memset(ppu->objPixelBuffer, 0, sizeof(ppu->objPixelBuffer));
  memset(ppu->objPriorityBuffer, 0, sizeof(ppu->objPriorityBuffer));
  if(!ppu->forcedBlank) ppu_evaluateSprites(ppu, line - 1);
  // actual line
  if(ppu->mode == 7) ppu_calculateMode7Starts(ppu, line);
  if(ppu->forcedBlank || ppu->brightness == 0) {
    ppu->bgLineValid = false;
    int row = (line - 1) + (ppu->evenFrame ? 0 : 239);
    uint8_t *dst = &ppu->pixelBuffer[row * ppu->pixelStride];
    int fmt = ppu->pixelOutputFormat;
    for(int x = 0; x < ppu->outputWidth; x++) {
      dst[0 + fmt] = 0;
      dst[1 + fmt] = 0;
      dst[2 + fmt] = 0;
      dst[4 + fmt] = 0;
      dst[5 + fmt] = 0;
      dst[6 + fmt] = 0;
      dst += 8;
    }
    return;
  }
  if(ppu->mode == 0 || ppu->mode == 1) {
    ppu_renderBgLine(ppu, line);
    ppu->bgLineValid = true;
  } else {
    ppu->bgLineValid = false;
  }
  for(int x = 0; x < ppu->outputWidth; x++) {
    ppu_handlePixel(ppu, x, line);
  }
}

void ppu_setPixelOutputFormat(Ppu* ppu, int pixelOutputFormat) {
  ppu->pixelOutputFormat = pixelOutputFormat;
}

static inline __attribute__((always_inline)) void ppu_handlePixel(Ppu* ppu, int x, int y) {
  int r = 0, r2 = 0;
  int g = 0, g2 = 0;
  int b = 0, b2 = 0;
  if(!ppu->forcedBlank) {
    int mainLayer = ppu_getPixel(ppu, x, y, false, &r, &g, &b);
    bool colorWindowState = ((ppu->lineWinActive >> 5) & 1) &&
      ((ppu->lineWinMask[5][x >> 3] >> (x & 7)) & 1);
    if(
      ppu->clipMode == 3 ||
      (ppu->clipMode == 2 && colorWindowState) ||
      (ppu->clipMode == 1 && !colorWindowState)
    ) {
      r = 0;
      g = 0;
      b = 0;
    }
    int secondLayer = 5; // backdrop
    bool mathEnabled = mainLayer < 6 && ppu->mathEnabled[mainLayer] && !(
      ppu->preventMathMode == 3 ||
      (ppu->preventMathMode == 2 && colorWindowState) ||
      (ppu->preventMathMode == 1 && !colorWindowState)
    );
    if((mathEnabled && ppu->addSubscreen) || ppu->pseudoHires || ppu->mode == 5 || ppu->mode == 6) {
      secondLayer = ppu_getPixel(ppu, x, y, true, &r2, &g2, &b2);
    }
    // TODO: subscreen pixels can be clipped to black as well
    // TODO: math for subscreen pixels (add/sub sub to main)
    if(mathEnabled) {
      if(ppu->subtractColor) {
        r -= (ppu->addSubscreen && secondLayer != 5) ? r2 : ppu->fixedColorR;
        g -= (ppu->addSubscreen && secondLayer != 5) ? g2 : ppu->fixedColorG;
        b -= (ppu->addSubscreen && secondLayer != 5) ? b2 : ppu->fixedColorB;
      } else {
        r += (ppu->addSubscreen && secondLayer != 5) ? r2 : ppu->fixedColorR;
        g += (ppu->addSubscreen && secondLayer != 5) ? g2 : ppu->fixedColorG;
        b += (ppu->addSubscreen && secondLayer != 5) ? b2 : ppu->fixedColorB;
      }
      if(ppu->halfColor && (secondLayer != 5 || !ppu->addSubscreen)) {
        r >>= 1;
        g >>= 1;
        b >>= 1;
      }
      if(r > 31) r = 31;
      if(g > 31) g = 31;
      if(b > 31) b = 31;
      if(r < 0) r = 0;
      if(g < 0) g = 0;
      if(b < 0) b = 0;
    }
    /* Wide View hides the native status-frame border while the wide field map
     * is active. During transitions and full-screen UI/menu screens the wide
     * map is inactive, which would otherwise reveal the original bordered
     * viewport in the center. Full-screen panels draw their double-line frame
     * one tile inside the edge (about 9..15 px), so black out that wider ring
     * as well to keep transitions flush with the extra side columns instead
     * of flashing the original border. */
    if(ppu->wideEnabled && !ppu->wideKeepPanelUI &&
       !(ppu->wideWorldMapValid && !ppu->wideMenuUI)) {
      int cx = x - PPU_WIDE_MARGIN;
      if(cx >= 0 && cx < 256 &&
         (cx < 16 || cx >= 240 || y < 16 || y >= 208)) {
        r = g = b = 0;
        r2 = g2 = b2 = 0;
      }
    }
    /* Full-screen UI panels fill the native viewport with a solid backdrop
     * tile that reads as the original bordered screen during transitions.
     * Replace that sampled panel fill with black too, leaving foreground text
     * and icons intact, so opening menus/transitions is clean black in the
     * wide viewport. */
    if(ppu->wideEnabled && !ppu->wideKeepPanelUI &&
       ppu->wideMenuUI && ppu->wideUiBgValid &&
       r == ppu->wideUiBgR && g == ppu->wideUiBgG && b == ppu->wideUiBgB) {
      r = g = b = 0;
      r2 = g2 = b2 = 0;
    }
    if(!(ppu->pseudoHires || ppu->mode == 5 || ppu->mode == 6)) {
      r2 = r; g2 = g; b2 = b;
    }
  }
  int row = (y - 1) + (ppu->evenFrame ? 0 : 239);
  uint8_t *dst = &ppu->pixelBuffer[row * ppu->pixelStride + x * 8];
  const uint8_t *lut = s_brightnessLut[ppu->brightness];
  dst[0 + ppu->pixelOutputFormat] = lut[b2];
  dst[1 + ppu->pixelOutputFormat] = lut[g2];
  dst[2 + ppu->pixelOutputFormat] = lut[r2];
  dst[4 + ppu->pixelOutputFormat] = lut[b];
  dst[5 + ppu->pixelOutputFormat] = lut[g];
  dst[6 + ppu->pixelOutputFormat] = lut[r];
}

static inline bool line_window_hit(const Ppu* ppu, int layer, int x) {
  return ((ppu->lineWinMask[layer][x >> 3] >> (x & 7)) & 1) != 0;
}

/* The game's field HUD routine ($81AEDB) draws the player health bar only
 * while $7E:1D7D (16-bit) is nonzero and bit 15 of $7E:2DE6 is clear.
 * Dialogue windows, menus and transitions set $7E:2DE6 bit 15 (e.g. $FFFE)
 * to hide the health bar; the Wide View relocation of the BG2 health-bar
 * block must be skipped then so the dialogue window stays intact. */
static inline bool ppu_hudBarVisible(const Ppu* ppu) {
  const uint8_t* ram = ppu->snes ? ppu->snes->ram : NULL;
  if(!ram) return false;
  uint16_t hudFlag = (uint16_t)(ram[0x1D7D] | ((uint16_t)ram[0x1D7E] << 8));
  uint16_t modeFlag = (uint16_t)(ram[0x2DE6] | ((uint16_t)ram[0x2DE7] << 8));
  return hudFlag != 0 && !(modeFlag & 0x8000);
}

/* BG tilemap entry covering native pixel (x,y) on `layer`. */
static inline uint16_t ppu_bgTileEntry(const Ppu* ppu, int layer, int x, int y) {
  const BgLayer* bg = &ppu->bgLayer[layer];
  int px = (x + bg->hScroll) & 0x3ff;
  int py = (y + bg->vScroll) & 0x3ff;
  bool wideTiles = bg->bigTiles || ppu->mode == 5 || ppu->mode == 6;
  int txBits = wideTiles ? 4 : 3;
  int tyBits = bg->bigTiles ? 4 : 3;
  int txHigh = wideTiles ? 0x200 : 0x100;
  int tyHigh = bg->bigTiles ? 0x200 : 0x100;
  uint16_t adr = bg->tilemapAdr +
                 (uint16_t)((((py >> tyBits) & 0x1f) << 5) | ((px >> txBits) & 0x1f));
  if((px & txHigh) && bg->tilemapWider) adr += 0x400;
  if((py & tyHigh) && bg->tilemapHigher)
    adr += bg->tilemapWider ? 0x800 : 0x400;
  return ppu->vram[adr & 0x7fff];
}

/* Health-bar tiles are entries with palette 3 and tile index $004..$015
 * (caps $004/$006/$007, segment fills $005/$008..$015); frame/window tiles
 * use other indices, so only genuine bar tiles are moved by Wide View. */
static inline bool ppu_isHealthBarTile(uint16_t tile) {
  unsigned idx = tile & 0x03ffu;
  return idx >= 0x004u && idx <= 0x015u && ((tile >> 10) & 7u) == 3u;
}

/* True when the player's field health bar is present in the BG2 tilemap.
 * The game's health-bar routine writes fixed right-end cap tiles at native
 * tile column 30, rows 1..3; dialogue/menu windows drawn over the HUD replace
 * them, so this doubles as a "health bar is actually visible" test. */
static inline bool ppu_hudBarPresent(const Ppu* ppu) {
  if(!ppu->layer[2].mainScreenEnabled) return false;
  return ppu_bgTileEntry(ppu, 2, 30 * 8, 1 * 8) == 0x6C04u &&
         ppu_bgTileEntry(ppu, 2, 30 * 8, 2 * 8) == 0x6C07u &&
         ppu_bgTileEntry(ppu, 2, 30 * 8, 3 * 8) == 0xEC04u;
}

static inline __attribute__((always_inline)) int ppu_getPixel(Ppu* ppu, int x, int y, bool sub, int* r, int* g, int* b) {
  // figure out which color is on this location on main- or subscreen, sets it in r, g, b
  // returns which layer it is: 0-3 for bg layer, 4 or 6 for sprites (depending on palette), 5 for backdrop
  bool wideEnabled = ppu->wideEnabled;
  int cx = wideEnabled ? x - PPU_WIDE_MARGIN : x;
  bool inCenter = cx >= 0 && cx < 256;
  int actMode = ppu->mode == 1 && ppu->bg3priority ? 8 : ppu->mode;
  actMode = ppu->mode == 7 && ppu->m7extBg ? 9 : actMode;
  const int* modeLayers = layersPerMode[actMode];
  const int* modePriorities = prioritysPerMode[actMode];
  int modeLayerCount = layerCountPerMode[actMode];
  bool wideField = wideEnabled && ppu->wideWorldMapValid && !ppu->wideMenuUI;
  bool hudBarVisible = ppu_hudBarVisible(ppu);
  bool hudBarPresent = ppu_hudBarPresent(ppu);
  bool worldWideMap = wideField && ppu->mode == 1 &&
                      ppu->bgLayer[0].tilemapAdr == 0x7000 &&
                      ppu->bgLayer[1].tilemapAdr == 0x7400;
  bool borderX = wideField && (cx < 8 || cx >= 248);
  bool objWideAllowed = !wideEnabled || inCenter || (ppu->wideWorldMapValid && !ppu->wideMenuUI);
  uint8_t baseMask = sub ? ppu->lineSubBaseMask : ppu->lineMainBaseMask;
  uint8_t winMask = sub ? ppu->lineSubWinMask : ppu->lineMainWinMask;
  uint8_t winActive = ppu->lineWinActive;
  int layer = 5;
  int pixel = 0;
  if(ppu->bgLineValid) {
    // Fast path for modes 0/1: BG layers were decoded once per scanline into
    // ppu->bgLine[][], packed with their tile priority in bit 15. Evaluate each
    // BG layer once and compare its mode-table rank instead of rescanning the
    // priority entry list up to 10 times per pixel.
    const uint8_t (*rank)[4] = s_layerRank[actMode];
    int best = 255;
    for(int curLayer = 0; curLayer < 4; curLayer++) {
      bool layerActive = ((baseMask >> curLayer) & 1) != 0;
      if(!layerActive && ((winMask >> curLayer) & 1) &&
         (winActive & (1u << curLayer))) {
        layerActive = !line_window_hit(ppu, curLayer, x);
      }
      if(!layerActive) continue;
      uint16_t packed = ppu->bgLine[curLayer][x];
      if(!packed) continue;
      int r = rank[curLayer][packed >> 15];
      if(r < best) {
        best = r;
        pixel = packed & 0x7fff;
        layer = curLayer;
      }
    }
    {
      bool layerActive = ((baseMask >> 4) & 1) != 0;
      if(!layerActive && ((winMask >> 4) & 1) && (winActive & (1u << 4)))
        layerActive = !line_window_hit(ppu, 4, x);
      if(layerActive && objWideAllowed) {
        int sp = ppu->objPixelBuffer[x];
        if(sp > 0) {
          int r = rank[4][ppu->objPriorityBuffer[x]];
          if(r < best) {
            best = r;
            pixel = sp;
            layer = 4;
          }
        }
      }
    }
    if(ppu->directColor && layer < 4 && bitDepthsPerMode[actMode][layer] == 8) {
      *r = ((pixel & 0x7) << 2) | ((pixel & 0x100) >> 7);
      *g = ((pixel & 0x38) >> 1) | ((pixel & 0x200) >> 8);
      *b = ((pixel & 0xc0) >> 3) | ((pixel & 0x400) >> 8);
    } else {
      uint16_t color = ppu->cgram[pixel & 0xff];
      *r = color & 0x1f;
      *g = (color >> 5) & 0x1f;
      *b = (color >> 10) & 0x1f;
    }
    if(layer == 4 && pixel < 0xc0) layer = 6;
    return layer;
  }
  for(int i = 0; i < modeLayerCount; i++) {
    int curLayer = modeLayers[i];
    int curPriority = modePriorities[i];
    bool layerActive = ((baseMask >> curLayer) & 1) != 0;
    if(!layerActive && ((winMask >> curLayer) & 1) &&
       (winActive & (1u << curLayer))) {
      layerActive = !line_window_hit(ppu, curLayer, x);
    }
    if(layerActive) {
      if(curLayer < 4) {
        // bg layer
        int lx = cx;
        int ly = y;
        BgLayer* bg = &ppu->bgLayer[curLayer];
        if(bg->mosaicEnabled && ppu->mosaicSize > 1) {
          lx -= lx % ppu->mosaicSize;
          ly -= (ly - ppu->mosaicStartLine) % ppu->mosaicSize;
        }
        bool wideBorder = false;
        if(wideField) wideBorder = borderX || ly < 8 || ly >= 216;
        /* Reconstruct the compact Wide View health bar from WRAM and keep
         * relocated popup blanking from erasing still-native boxes; mirror
         * ppu_renderBgLine. */
        bool barCell = false, barHide = false;
        uint16_t barPacked = 0;
        int popupDraw = -1;
        bool popupHide = false;
        if(wideField && curLayer == 2) {
          if(hudBarVisible && hudBarPresent) {
            if(x >= 258 && y < 24)
              barCell = ppu_wideHudBarPixelRaw(ppu, x, y, curLayer, &barPacked);
            if(!barCell && x >= 200 && x < 296 && y >= 8 && y < 32 &&
               ppu_isHealthBarTile(ppu_bgTileEntry(ppu, 2, x - 48, y)))
              barHide = true;
          }
          for(int p = 0; p < ppu->widePopupCount; p++) {
            int dx0 = ppu->widePopupDstX[p];
            int dy0 = ppu->widePopupDstY[p];
            if(x >= dx0 && x < dx0 + ppu->widePopupDstW[p] &&
               y >= dy0 && y < dy0 + ppu->widePopupDstH[p]) {
              popupDraw = p; /* higher window handles draw on top */
            }
          }
          popupHide = ppuPopupOldHide(ppu, cx, y);
        }
        if(popupDraw >= 0) {
          int p = popupDraw;
          uint16_t ppacked = ppu_getWidePopupRaw(ppu, p, x, y, curLayer);
          if(ppacked && (int)(ppacked >> 15) == (int)curPriority)
            pixel = ppacked & 0x7fff;
          else
            pixel = 0;
        } else if(barCell) {
          if(barPacked && (int)(barPacked >> 15) == (int)curPriority)
            pixel = barPacked & 0x7fff;
          else
            pixel = 0;
        } else if(barHide) {
          pixel = 0;
        } else if(popupHide) {
          pixel = 0;
        } else if(worldWideMap && (curLayer == 0 || curLayer == 1)) {
          pixel = ppu_getPixelForWideMapBg(ppu, cx, ly, curLayer, curPriority);
        } else if(wideEnabled && !inCenter) {
          // Extra viewport columns: world BG0/BG1 comes from the WRAM map
          // buffers; fixed HUD/UI layers (BG2/BG3) stay anchored to the
          // centered 256-pixel native screen.
          pixel = 0;
        } else if(wideBorder && (curLayer == 0 || curLayer == 1)) {
          // The native HUD border covered these VRAM cells; source them from
          // the full WRAM field map so unmasking the border is seamless.
          pixel = ppu_getPixelForWideMapBg(ppu, cx, ly, curLayer, curPriority);
        } else if(wideEnabled && curLayer == 2 && inCenter && wideBorder) {
          // Hide the native status-frame border in Wide View so the centered
          // HUD/UI content sits directly over the full-width field image.
          pixel = 0;
        } else if(ppu->mode == 7) {
          pixel = ppu_getPixelForMode7(ppu, lx, curLayer, curPriority);
        } else {
          lx += bg->hScroll;
          if(ppu->mode == 5 || ppu->mode == 6) {
            lx *= 2;
            lx += (sub || bg->mosaicEnabled) ? 0 : 1;
            if(ppu->interlace) {
              ly *= 2;
              ly += (ppu->evenFrame || bg->mosaicEnabled) ? 0 : 1;
            }
          }
          ly += bg->vScroll;
          if(ppu->mode == 2 || ppu->mode == 4 || ppu->mode == 6) {
            ppu_handleOPT(ppu, curLayer, &lx, &ly);
          }
          pixel = ppu_getPixelForBgLayer(
            ppu, lx & 0x3ff, ly & 0x3ff,
            curLayer, curPriority
          );
        }
      } else {
        // get a pixel from the sprite buffer (wide-aware line buffer indexed
        // by logical viewport x)
        pixel = 0;
        if(objWideAllowed && ppu->objPriorityBuffer[x] == curPriority)
          pixel = ppu->objPixelBuffer[x];
      }
    }
    if(pixel > 0) {
      layer = curLayer;
      break;
    }
  }
  if(ppu->directColor && layer < 4 && bitDepthsPerMode[actMode][layer] == 8) {
    *r = ((pixel & 0x7) << 2) | ((pixel & 0x100) >> 7);
    *g = ((pixel & 0x38) >> 1) | ((pixel & 0x200) >> 8);
    *b = ((pixel & 0xc0) >> 3) | ((pixel & 0x400) >> 8);
  } else {
    uint16_t color = ppu->cgram[pixel & 0xff];
    *r = color & 0x1f;
    *g = (color >> 5) & 0x1f;
    *b = (color >> 10) & 0x1f;
  }
  if(layer == 4 && pixel < 0xc0) layer = 6; // sprites with palette color < 0xc0
  return layer;
}

static void ppu_handleOPT(Ppu* ppu, int layer, int* lx, int* ly) {
  int x = *lx;
  int y = *ly;
  int column = 0;
  if(ppu->mode == 6) {
    column = ((x - (x & 0xf)) - ((ppu->bgLayer[layer].hScroll * 2) & 0xfff0)) >> 4;
  } else {
    column = ((x - (x & 0x7)) - (ppu->bgLayer[layer].hScroll & 0xfff8)) >> 3;
  }
  if(column > 0) {
    // fetch offset values from layer 3 tilemap
    int valid = layer == 0 ? 0x2000 : 0x4000;
    uint16_t hOffset = ppu_getOffsetValue(ppu, column - 1, 0);
    uint16_t vOffset = 0;
    if(ppu->mode == 4) {
      if(hOffset & 0x8000) {
        vOffset = hOffset;
        hOffset = 0;
      }
    } else {
      vOffset = ppu_getOffsetValue(ppu, column - 1, 1);
    }
    if(ppu->mode == 6) {
      // TODO: not sure if correct
      if(hOffset & valid) *lx = (((hOffset & 0x3f8) + (column * 8)) * 2) | (x & 0xf);
    } else {
      if(hOffset & valid) *lx = ((hOffset & 0x3f8) + (column * 8)) | (x & 0x7);
    }
    // TODO: not sure if correct for interlace
    if(vOffset & valid) *ly = (vOffset & 0x3ff) + (y - ppu->bgLayer[layer].vScroll);
  }
}

static uint16_t ppu_getOffsetValue(Ppu* ppu, int col, int row) {
  int x = col * 8 + ppu->bgLayer[2].hScroll;
  int y = row * 8 + ppu->bgLayer[2].vScroll;
  int tileBits = ppu->bgLayer[2].bigTiles ? 4 : 3;
  int tileHighBit = ppu->bgLayer[2].bigTiles ? 0x200 : 0x100;
  uint16_t tilemapAdr = ppu->bgLayer[2].tilemapAdr + (((y >> tileBits) & 0x1f) << 5 | ((x >> tileBits) & 0x1f));
  if((x & tileHighBit) && ppu->bgLayer[2].tilemapWider) tilemapAdr += 0x400;
  if((y & tileHighBit) && ppu->bgLayer[2].tilemapHigher) tilemapAdr += ppu->bgLayer[2].tilemapWider ? 0x800 : 0x400;
  return ppu->vram[tilemapAdr & 0x7fff];
}

static int ppu_decodeTilePixelSlow(Ppu* ppu, int layer, uint16_t tile, int x, int y,
                                   int bitDepth, bool wideTiles, bool priority) {
  (void)priority;
  BgLayer* bg = &ppu->bgLayer[layer];
  // fast path: ordinary 8x8 tiles, no big/wide tiles; populate the decoded
  // row cache so the next 7 pixels sharing this tile are a simple lookup.
  if(!wideTiles && !bg->bigTiles) {
    uint8_t ybits = (uint8_t)(y & 7);
    BgTileCache* cache = &ppu->bgTileCache[layer];
    int row = (tile & 0x8000) ? 7 - (y & 0x7) : (y & 0x7);
    int tileBase = bg->tileAdr + ((tile & 0x3ff) * 4 * bitDepth) + row;
    uint16_t plane1 = ppu->vram[tileBase & 0x7fff];
    uint16_t plane2 = 0, plane3 = 0, plane4 = 0;
    if(bitDepth > 2) plane2 = ppu->vram[(tileBase + 8) & 0x7fff];
    if(bitDepth > 4) {
      plane3 = ppu->vram[(tileBase + 16) & 0x7fff];
      plane4 = ppu->vram[(tileBase + 24) & 0x7fff];
    }
    int paletteNum = (tile & 0x1c00) >> 10;
    if(ppu->mode == 0) paletteNum += 8 * layer;
    int palBase = (bitDepth == 2) ? (paletteNum << 2)
                : (bitDepth == 4) ? (paletteNum << 4)
                                  : (paletteNum << 8);
    bool hflip = (tile & 0x4000) != 0;
    for(int xm = 0; xm < 8; xm++) {
      int col = hflip ? xm : 7 - xm;
      uint16_t b1 = (uint16_t)((plane1 >> col) & 0x0101);
      int pixel = (b1 & 1) | ((b1 >> 7) & 2);
      if(bitDepth > 2) {
        uint16_t b2 = (uint16_t)((plane2 >> col) & 0x0101);
        pixel |= ((b2 & 1) << 2) | ((b2 & 0x100) >> 5);
      }
      if(bitDepth > 4) {
        uint16_t b3 = (uint16_t)((plane3 >> col) & 0x0101);
        pixel |= ((b3 & 1) << 4) | ((b3 & 0x100) >> 3);
        uint16_t b4 = (uint16_t)((plane4 >> col) & 0x0101);
        pixel |= ((b4 & 1) << 6) | ((b4 & 0x100) >> 1);
      }
      cache->pixels[xm] = pixel ? (uint16_t)(palBase + pixel) : 0;
    }
    cache->valid = true;
    cache->tile = tile;
    cache->tileAdr = bg->tileAdr;
    cache->mode = ppu->mode;
    cache->ybits = ybits;
    cache->bitDepth = (uint8_t)bitDepth;
    return cache->pixels[x & 7];
  }
  // general path (big/wide tiles, modes 5/6)
  int paletteNum = (tile & 0x1c00) >> 10;
  int row = (tile & 0x8000) ? 7 - (y & 0x7) : (y & 0x7);
  int col = (tile & 0x4000) ? (x & 0x7) : 7 - (x & 0x7);
  int tileNum = tile & 0x3ff;
  if(wideTiles) {
    if(((bool) (x & 8)) ^ ((bool) (tile & 0x4000))) tileNum += 1;
  }
  if(bg->bigTiles) {
    if(((bool) (y & 8)) ^ ((bool) (tile & 0x8000))) tileNum += 0x10;
  }
  if(ppu->mode == 0) paletteNum += 8 * layer;
  int tileBase = bg->tileAdr + ((tileNum & 0x3ff) * 4 * bitDepth) + row;
  uint16_t plane1 = ppu->vram[tileBase & 0x7fff];
  uint16_t b1 = (uint16_t)((plane1 >> col) & 0x0101);
  int pixel = (b1 & 1) | ((b1 >> 7) & 2);
  if(bitDepth > 2) {
    uint16_t plane2 = ppu->vram[(tileBase + 8) & 0x7fff];
    uint16_t b2 = (uint16_t)((plane2 >> col) & 0x0101);
    pixel |= ((b2 & 1) << 2) | ((b2 & 0x100) >> 5);
  }
  if(bitDepth > 4) {
    uint16_t plane3 = ppu->vram[(tileBase + 16) & 0x7fff];
    uint16_t b3 = (uint16_t)((plane3 >> col) & 0x0101);
    pixel |= ((b3 & 1) << 4) | ((b3 & 0x100) >> 3);
    uint16_t plane4 = ppu->vram[(tileBase + 24) & 0x7fff];
    uint16_t b4 = (uint16_t)((plane4 >> col) & 0x0101);
    pixel |= ((b4 & 1) << 6) | ((b4 & 0x100) >> 1);
  }
  if(pixel == 0) return 0;
  if(bitDepth == 2) return (paletteNum << 2) + pixel;
  if(bitDepth == 4) return (paletteNum << 4) + pixel;
  return (paletteNum << 8) + pixel;
}

static inline int ppu_decodeTilePixelRaw(Ppu* ppu, int layer, uint16_t tile, int x, int y,
                                         int bitDepth, bool wideTiles) {
  if(!wideTiles) {
    BgLayer* bg = &ppu->bgLayer[layer];
    if(!bg->bigTiles) {
      uint8_t ybits = (uint8_t)(y & 7);
      BgTileCache* cache = &ppu->bgTileCache[layer];
      if(cache->valid && cache->tile == tile && cache->tileAdr == bg->tileAdr &&
         cache->mode == ppu->mode && cache->ybits == ybits &&
         cache->bitDepth == (uint8_t)bitDepth) {
        return cache->pixels[x & 7];
      }
    }
  }
  return ppu_decodeTilePixelSlow(ppu, layer, tile, x, y, bitDepth, wideTiles, false);
}

static inline int ppu_decodeTilePixel(Ppu* ppu, int layer, uint16_t tile, int x, int y,
                                      int bitDepth, bool wideTiles, bool priority) {
  if(((bool) (tile & 0x2000)) != priority) return 0;
  return ppu_decodeTilePixelRaw(ppu, layer, tile, x, y, bitDepth, wideTiles);
}

static inline __attribute__((always_inline)) uint16_t ppu_getPixelForBgLayerRaw(
    Ppu* ppu, int x, int y, int layer) {
  // figure out address of tilemap word and read it
  BgLayer* bg = &ppu->bgLayer[layer];
  BgRowCache* rc = &ppu->bgRowCache[layer];
  uint8_t mode = ppu->mode;
  if(!rc->valid || rc->y != (uint16_t)y || rc->tilemapAdr != bg->tilemapAdr ||
     rc->mode != mode || rc->wider != bg->tilemapWider ||
     rc->higher != bg->tilemapHigher || rc->bigTiles != bg->bigTiles) {
    bool wideTiles = bg->bigTiles || mode == 5 || mode == 6;
    int tileBitsX = wideTiles ? 4 : 3;
    int tileHighBitX = wideTiles ? 0x200 : 0x100;
    int tileBitsY = bg->bigTiles ? 4 : 3;
    int tileHighBitY = bg->bigTiles ? 0x200 : 0x100;
    int rowTerm = ((y >> tileBitsY) & 0x1f) << 5;
    if((y & tileHighBitY) && bg->tilemapHigher)
      rowTerm += bg->tilemapWider ? 0x800 : 0x400;
    rc->valid = true;
    rc->lastAdrValid = false;
    rc->wideTiles = wideTiles;
    rc->wider = bg->tilemapWider;
    rc->higher = bg->tilemapHigher;
    rc->bigTiles = bg->bigTiles;
    rc->y = (uint16_t)y;
    rc->tilemapAdr = bg->tilemapAdr;
    rc->mode = mode;
    rc->bitDepth = (uint8_t)bitDepthsPerMode[mode][layer];
    rc->tileBitsX = tileBitsX;
    rc->tileHighBitX = tileHighBitX;
    rc->rowTerm = rowTerm;
  }
  int tilemapAdr = bg->tilemapAdr + rc->rowTerm + ((x >> rc->tileBitsX) & 0x1f);
  if((x & rc->tileHighBitX) && bg->tilemapWider) tilemapAdr += 0x400;
  uint16_t tile;
  uint16_t vramAdr = (uint16_t)(tilemapAdr & 0x7fff);
  if(rc->lastAdrValid && rc->lastTilemapAdr == vramAdr) {
    tile = rc->lastTile;
  } else {
    tile = ppu->vram[vramAdr];
    rc->lastTilemapAdr = vramAdr;
    rc->lastTile = tile;
    rc->lastAdrValid = true;
  }
  int px = ppu_decodeTilePixelRaw(ppu, layer, tile, x, y,
                                  rc->bitDepth, rc->wideTiles);
  return px ? (uint16_t)(px | ((tile & 0x2000) ? 0x8000 : 0)) : 0;
}

static inline __attribute__((always_inline)) int ppu_getPixelForBgLayer(
    Ppu* ppu, int x, int y, int layer, bool priority) {
  uint16_t packed = ppu_getPixelForBgLayerRaw(ppu, x, y, layer);
  if(!packed) return 0;
  if((int)(packed >> 15) != (int)priority) return 0;
  return packed & 0x7fff;
}

/* Reconstruct a Wide View popup from its own window record instead of the
 * composited native BG2 tilemap.  The game draws overlapping windows into the
 * same BG2 tilemap cells (higher handles overwrite lower ones), so sampling
 * the native tilemap for a relocated popup can pull in pixels from another
 * popup that was open at the same time.  The pixel-font text is rendered at
 * native 1:1 resolution from the window's own text tile range while a compact
 * procedural border/padding keeps the box smaller and crisp. */
static uint16_t ppu_getWidePopupRaw(Ppu* ppu, int p, int x, int y, int layer) {
  int dstX = ppu->widePopupDstX[p];
  int dstY = ppu->widePopupDstY[p];
  int dw = ppu->widePopupDstW[p];
  int dh = ppu->widePopupDstH[p];
  int lx = x - dstX;
  int ly = y - dstY;
  if(lx < 0 || ly < 0 || lx >= dw || ly >= dh) return 0;
  int cols = ppu->widePopupW[p] >> 3;
  int rows = ppu->widePopupH[p] >> 3;
  uint16_t flags = ppu->widePopupFlags[p];
  int bitDepth = bitDepthsPerMode[ppu->mode][layer];
  int paletteNum = (int)((flags & 0x1c00u) >> 10);
  if(ppu->mode == 0) paletteNum += 8 * layer;
  int palBase = (bitDepth == 2) ? (paletteNum << 2)
              : (bitDepth == 4) ? (paletteNum << 4)
                                : (paletteNum << 8);
  uint16_t fill = (uint16_t)(palBase + 3);
  /* Native window tiles all use the high BG priority bit (tile bit $2000,
   * packed pixel bit $8000).  The procedural border/fill must carry the same
   * priority or the field background layers will cover the box and leave
   * only the text visible over water/floor tiles. */
  if(lx == 0 || ly == 0 || lx == dw - 1 || ly == dh - 1)
    return (uint16_t)((palBase + 1) | 0x8000); /* bright outer border */
  if(lx == 1 || ly == 1 || lx == dw - 2 || ly == dh - 2)
    return (uint16_t)((palBase + 2) | 0x8000); /* white inner border */
  int offX = PPU_WIDE_POPUP_BORDER + PPU_WIDE_POPUP_PAD_X;
  int offY = PPU_WIDE_POPUP_BORDER + PPU_WIDE_POPUP_PAD_Y;
  int tx = lx - offX;
  int ty = ly - offY;
  int textW = (cols - 2) * 8;
  int textH = (rows - 2) * 8;
  if(tx < 0 || ty < 0 || tx >= textW || ty >= textH)
    return (uint16_t)(fill | 0x8000);
  int cellX = tx >> 3;
  int cellY = ty >> 3;
  int innerCols = cols - 2;
  int idx = cellY * innerCols + cellX;
  int tlen = ppu->widePopupTextLen[p];
  idx = (tlen > 0) ? (idx % tlen) : 0;
  uint16_t tile = (uint16_t)((ppu->widePopupTextStart[p] + idx) | flags);
  BgLayer* bg = &ppu->bgLayer[layer];
  bool wideTiles = bg->bigTiles || ppu->mode == 5 || ppu->mode == 6;
  int pix = ppu_decodeTilePixelRaw(ppu, layer, tile, tx, ty, bitDepth, wideTiles);
  if(!pix) return (uint16_t)(fill | 0x8000);
  return (uint16_t)(pix | 0x8000u); /* popup tiles use high BG priority */
}

static void ppuWideMapScroll(Ppu* ppu, int layer, int* scrollX, int* scrollY) {
  const uint8_t* ram = ppu->snes->ram;
  uint16_t wramScrollX = (uint16_t)(ram[0x0ce0] | (ram[0x0ce1] << 8));
  uint16_t wramScrollY = (uint16_t)(ram[0x0ce2] | (ram[0x0ce3] << 8));
  int sx = (int)(wramScrollX >> 2);
  int sy = (int)(wramScrollY >> 2);
  // Prefer the low 8-bit scroll actually written to the PPU registers and use
  // WRAM only for the 256-pixel page. At page crossings the register may still
  // show the previous page while WRAM already has the next one, so recover the
  // page by aligning the register's signed delta to the WRAM page.
  int regX = (int)ppu->bgLayer[layer].hScroll & 0xff;
  int regY = (int)ppu->bgLayer[layer].vScroll & 0xff;
  int dx = regX - (sx & 0xff);
  int dy = regY - (sy & 0xff);
  if(dx > 128) sx -= 256;
  else if(dx < -128) sx += 256;
  if(dy > 128) sy -= 256;
  else if(dy < -128) sy += 256;
  *scrollX = (sx & ~0xff) | regX;
  *scrollY = (sy & ~0xff) | regY;
}

/* Reconstruct the exact native BG2 field health-bar tilemap cells that
 * $81AEDB writes into columns 19..30, rows 1..3, from the WRAM values it uses
 * (maximum health $7E:3C00 and current health via the $8DB8E4 pointer =
 * $7E:33DE).  Wide View draws the compact top-right bar from this instead of
 * the live BG2 tilemap, which a dialogue/choice window may have overwritten
 * before it was relocated. */
static void ppuBuildWideHudBarTiles(Ppu* ppu) {
  memset(ppu->wideHudBarTiles, 0, sizeof(ppu->wideHudBarTiles));
  if(!ppu->snes || !ppu->snes->ram) return;
  const uint8_t* ram = ppu->snes->ram;
  unsigned maxhp = ram[0x3C00];
  unsigned cur = ram[0x33DE];
  if(maxhp == 0) return;
  static const uint16_t mid_tiles[31] = {
    0x2c08, 0x2c08, 0x2c09, 0x2c09, 0x2c0a, 0x2c0a, 0x2c0a,
    0x2c0b, 0x2c0b, 0x2c0c, 0x2c0c, 0x2c0d, 0x2c0d, 0x2c0d,
    0x2c0e, 0x2c0e, 0x2c0e, 0x2c0f, 0x2c0f, 0x2c10, 0x2c11,
    0x2c11, 0x2c12, 0x2c12, 0x2c13, 0x2c13, 0x2c13, 0x2c14,
    0x2c14, 0x2c15, 0x2c15
  };
  unsigned q = maxhp / 20u;
  unsigned rem = maxhp % 20u;
  int x = 0x14;
  for(unsigned i = 0; i < q; i++) {
    int col = 19 + x / 2;
    if(col >= 19 && col <= 30) {
      int off = col - 19;
      ppu->wideHudBarTiles[0 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c05;
      ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c10;
      ppu->wideHudBarTiles[2 * PPU_WIDE_HUD_BAR_COLS + off] = 0xac05;
    }
    x -= 2;
    if(x < 0) break;
  }
  int term = 19 + x / 2;
  if(term >= 19 && term <= 30) {
    int off = term - 19;
    if(rem) {
      ppu->wideHudBarTiles[0 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c06;
      ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c15;
      ppu->wideHudBarTiles[2 * PPU_WIDE_HUD_BAR_COLS + off] = 0xac06;
    } else {
      ppu->wideHudBarTiles[0 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c04;
      ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + off] = 0x2c07;
      ppu->wideHudBarTiles[2 * PPU_WIDE_HUD_BAR_COLS + off] = 0xac04;
    }
  }
  ppu->wideHudBarTiles[0 * PPU_WIDE_HUD_BAR_COLS + 11] = 0x6c04;
  ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + 11] = 0x6c07;
  ppu->wideHudBarTiles[2 * PPU_WIDE_HUD_BAR_COLS + 11] = 0xec04;

  unsigned a = cur + 19u;
  if(rem) a -= 10u;
  unsigned q2 = a / 20u;
  unsigned r2 = a % 20u;
  int y = (int)q - (int)q2;
  x = 0x14;
  while(y > 0) {
    int col = 19 + x / 2;
    if(col >= 19 && col <= 30)
      ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + (col - 19)] = 0x2c08;
    x -= 2;
    y--;
    if(x < 0) break;
  }
  if(!(rem == 0u && cur == 0u)) {
    unsigned idx = r2;
    if(rem && cur < 11u) idx += 11u;
    if(idx > 30u) idx = 30u;
    int col = 19 + x / 2;
    if(col >= 19 && col <= 30)
      ppu->wideHudBarTiles[1 * PPU_WIDE_HUD_BAR_COLS + (col - 19)] =
        mid_tiles[idx];
  }
}

static inline uint16_t ppu_wideHudBarTileAt(const Ppu* ppu, int sx, int sy,
                                            int layer) {
  if(ppu->mode != 1) return 0;
  const BgLayer* bg = &ppu->bgLayer[layer];
  int px = (sx + bg->hScroll) & 0x3ff;
  int py = (sy + bg->vScroll) & 0x3ff;
  if(px >= 256 || py >= 256) return 0;
  int col = px >> 3;
  int row = py >> 3;
  if(col < 19 || col > 30 || row < 1 || row > 3) return 0;
  return ppu->wideHudBarTiles[(row - 1) * PPU_WIDE_HUD_BAR_COLS + (col - 19)];
}

static bool ppu_wideHudBarPixelRaw(Ppu* ppu, int x, int y, int layer,
                                   uint16_t* out) {
  if(!out || layer != 2 || x < 258 || y >= 24) return false;
  int sx = x - 106;
  int sy = y + 9;
  uint16_t tile = ppu_wideHudBarTileAt(ppu, sx, sy, layer);
  if(!tile) return false;
  BgLayer* bg = &ppu->bgLayer[layer];
  int px = (sx + bg->hScroll) & 0x3ff;
  int py = (sy + bg->vScroll) & 0x3ff;
  bool wideTiles = bg->bigTiles || ppu->mode == 5 || ppu->mode == 6;
  int pix = ppu_decodeTilePixelRaw(ppu, layer, tile, px, py,
                                   bitDepthsPerMode[ppu->mode][layer], wideTiles);
  *out = pix ? (uint16_t)(pix | ((tile & 0x2000u) ? 0x8000u : 0u)) : 0u;
  return true;
}

/* Locate field-mode BG2 popup windows that Wide View relocates to the wider
 * screen edges.  The game stores up to 16 window records ($7E:0242 active
 * flag, $7E:2000 tilemap base, $7E:2020 columns, $7E:2040 rows, $7E:2180
 * palette/style bits).  Active text popups are anchored to the native
 * viewport margins:
 *   - Right-anchored boxes end at native column 30 (pointer target-name
 *     labels at row 23, weapon/action notices, not-enough-Nuyen notices and
 *     right-aligned speech lines).  Wide View moves them one margin right.
 *   - Left-anchored boxes start at native column 2 (Examine responses,
 *     scripted thought/response boxes, item prompts, "Too far" notices and
 *     bottom key notices), and green thought lines use the same left cluster
 *     indented to columns 4..6.  Wide View redraws the left cluster with a
 *     compact border and anchors it to the bottom-left corner, preserving its
 *     relative indentation.  Right-anchored boxes (pointer target-name labels
 *     and right-aligned notices) are compacted the same way and anchor to the
 *     bottom-right corner, so the examine and mouse-over boxes line up on the
 *     same bottom edge and sit close to the screen corners while their pixel
 *     text stays at native 1:1 resolution.
 * Multiple simultaneous boxes are supported (e.g. two-line thought stacks). */
static void ppuUpdateWidePopups(Ppu* ppu) {
  ppu->widePopupCount = 0;
  for(int i = 0; i < 16; i++) {
    ppu->wideWindowActive[i] = false;
    ppu->wideWindowX[i] = 0;
    ppu->wideWindowY[i] = 0;
    ppu->wideWindowW[i] = 0;
    ppu->wideWindowH[i] = 0;
    ppu->wideWindowPopup[i] = -1;
  }
  if(!ppu->wideEnabled || !ppu->snes || !ppu->snes->ram) return;
  const uint8_t* ram = ppu->snes->ram;
  for(int i = 0; i < 16; i++) {
    int h = i * 2;
    uint16_t active = (uint16_t)(ram[0x0242 + h] | (ram[0x0243 + h] << 8));
    if(active != 0xFFFFu) continue;
    uint16_t rows = (uint16_t)(ram[0x2040 + h] | (ram[0x2041 + h] << 8));
    uint16_t cols = (uint16_t)(ram[0x2020 + h] | (ram[0x2021 + h] << 8));
    if(rows == 0 || cols == 0) continue;
    uint16_t tm = (uint16_t)(ram[0x2000 + h] | (ram[0x2001 + h] << 8));
    uint16_t tile = (uint16_t)(tm >> 1);
    int tx = tile & 31;
    int ty = tile >> 5;
    if(tx + (int)cols > 32 || ty + (int)rows > 32) continue;
    int px = tx * 8;
    int py = ty * 8;
    int pw = (int)cols * 8;
    int ph = (int)rows * 8;
    ppu->wideWindowActive[i] = true;
    ppu->wideWindowX[i] = px;
    ppu->wideWindowY[i] = py;
    ppu->wideWindowW[i] = pw;
    ppu->wideWindowH[i] = ph;
    ppu->wideWindowPopup[i] = -1;
    if(rows < 3u || cols < 3u || cols >= 30u) continue;
    uint16_t flags = (uint16_t)(ram[0x2180 + h] | (ram[0x2181 + h] << 8));
    uint16_t textStart = (uint16_t)(ram[0x2060 + h] | (ram[0x2061 + h] << 8));
    uint16_t textLen = (uint16_t)(ram[0x20a0 + h] | (ram[0x20a1 + h] << 8));
    int dx = 0;
    if(tx >= 1 && tx + (int)cols == 30) {
      dx = PPU_WIDE_MARGIN;
    } else if(tx == 2 ||
              (((flags & 0x0800u) != 0u) && tx >= 3 && tx <= 6)) {
      dx = -PPU_WIDE_MARGIN;
    } else {
      continue;
    }
    if(ppu->widePopupCount >= PPU_WIDE_POPUP_MAX) continue;
    int p = ppu->widePopupCount++;
    int textW = ((int)cols - 2) * 8;
    int textH = ((int)rows - 2) * 8;
    int dw = textW + 2 * (PPU_WIDE_POPUP_BORDER + PPU_WIDE_POPUP_PAD_X);
    int dh = textH + 2 * (PPU_WIDE_POPUP_BORDER + PPU_WIDE_POPUP_PAD_Y);
    if(dw < 1) dw = 1;
    if(dh < 1) dh = 1;
    /* Bottom-row boxes (examine responses, prompts, bottom notices and
     * pointer target-name labels) share one bottom edge just inside the
     * corner margin.  Top notices keep their relative vertical stacking but
     * move toward the top-left corner. */
    int dstY;
    if(py + ph >= 184) {
      dstY = 224 - PPU_WIDE_POPUP_MARGIN - dh;
    } else {
      int rel = py > 16 ? py - 16 : 0;
      dstY = PPU_WIDE_POPUP_MARGIN + rel / 2;
    }
    int dstX;
    if(dx > 0) {
      dstX = PPU_WIDE_WIDTH - PPU_WIDE_POPUP_MARGIN - dw;
    } else {
      int rel = px > 16 ? px - 16 : 0;
      dstX = PPU_WIDE_POPUP_MARGIN + rel;
    }
    if(dstX < 0) dstX = 0;
    if(dstX > PPU_WIDE_WIDTH - dw) dstX = PPU_WIDE_WIDTH - dw;
    if(dstY < 0) dstY = 0;
    if(dstY > 224 - dh) dstY = 224 - dh;
    ppu->widePopupX[p] = px;
    ppu->widePopupY[p] = py;
    ppu->widePopupW[p] = pw;
    ppu->widePopupH[p] = ph;
    ppu->widePopupDx[p] = dx;
    ppu->widePopupDstX[p] = dstX;
    ppu->widePopupDstY[p] = dstY;
    ppu->widePopupDstW[p] = dw;
    ppu->widePopupDstH[p] = dh;
    ppu->widePopupFlags[p] = flags;
    ppu->widePopupTextStart[p] = textStart;
    ppu->widePopupTextLen[p] = textLen;
    ppu->wideWindowPopup[i] = p;
  }
}

/* True when a native BG2 pixel is inside an old (relocated) popup rectangle
 * that should be blanked.  If a separate active window is still native at
 * that pixel and is on top (e.g. a centered Yes/No box drawn over a dialogue),
 * keep it instead of punching a hole through it. */
static bool ppuPopupOldHide(const Ppu* ppu, int nx, int y) {
  bool covered = false;
  for(int p = 0; p < ppu->widePopupCount; p++) {
    if(nx >= ppu->widePopupX[p] &&
       nx < ppu->widePopupX[p] + ppu->widePopupW[p] &&
       y >= ppu->widePopupY[p] &&
       y < ppu->widePopupY[p] + ppu->widePopupH[p]) {
      covered = true;
      break;
    }
  }
  if(!covered) return false;
  int owner = -1;
  for(int i = 0; i < 16; i++) {
    if(!ppu->wideWindowActive[i]) continue;
    if(nx >= ppu->wideWindowX[i] &&
       nx < ppu->wideWindowX[i] + ppu->wideWindowW[i] &&
       y >= ppu->wideWindowY[i] &&
       y < ppu->wideWindowY[i] + ppu->wideWindowH[i])
      owner = i;
  }
  if(owner < 0) return true;
  return ppu->wideWindowPopup[owner] >= 0;
}

static void ppuUpdateWideState(Ppu* ppu, int line) {
  ppu->wideMenuUI = false;
  if(!ppu->wideEnabled) {
    ppu->wideWorldMapValid = false;
    ppu->wideKeepPanelUI = false;
    ppu->widePopupCount = 0;
    return;
  }
  const uint8_t* ram = ppu->snes ? ppu->snes->ram : NULL;
  ppuUpdateWidePopups(ppu);
  if(line <= 1) {
    ppu->wideKeepPanelUI = false;
    ppuBuildWideHudBarTiles(ppu);
  }
  /* $1F7E is set by the Start/Y full-screen character/status menu
   * ($80EA5E) and cleared when it closes ($80ECBF). Keep its native frame and
   * panel fill instead of treating the whole screen as transition cleanup. */
  if(ram && (ram[0x1f7e] != 0 || ram[0x1f7f] != 0))
    ppu->wideKeepPanelUI = true;
  if(ram) {
    for(int layer = 0; layer < 4; layer++)
      ppuWideMapScroll(ppu, layer, &ppu->wideScrollX[layer],
                       &ppu->wideScrollY[layer]);
  }

  // Full-screen BG3 UI (menus/status panels) covers several sample points.
  ppu->wideUiBgValid = false;
  if(ppu->mode == 1 && ppu->layer[2].mainScreenEnabled) {
    static const int pts[4][2] = {{24, 24}, {232, 24}, {24, 200}, {232, 200}};
    bool allOpaque = true;
    int bgSample = 0;
    for(int i = 0; i < 4; i++) {
      int x = pts[i][0] + (int)ppu->bgLayer[2].hScroll;
      int y = pts[i][1] + (int)ppu->bgLayer[2].vScroll;
      int px = ppu_getPixelForBgLayer(ppu, x, y, 2, false);
      if(px == 0) px = ppu_getPixelForBgLayer(ppu, x, y, 2, true);
      if(px == 0) { allOpaque = false; break; }
      if(i == 0) bgSample = px;
    }
    ppu->wideMenuUI = allOpaque;
    if(allOpaque) {
      uint16_t color = ppu->cgram[bgSample & 0xff];
      ppu->wideUiBgR = (uint8_t)(color & 0x1f);
      ppu->wideUiBgG = (uint8_t)((color >> 5) & 0x1f);
      ppu->wideUiBgB = (uint8_t)((color >> 10) & 0x1f);
      ppu->wideUiBgValid = true;

      /* Scripted dialogue/choice screens draw stacked panels with an inner
       * full-width horizontal border around native y=107..114. The native
       * status screen only has an outer viewport frame. Detect that interior
       * divider in BG3 once per frame so Wide View keeps the dialogue's
       * original frame and panel fill (and doesn't depend on the script menu's
       * temporary $1DC3 state, which clears while the dialogue is still
       * displayed). */
      if(line <= 1) for(int y = 100; y <= 124 && !ppu->wideKeepPanelUI; y += 2) {
        int nonFill = 0;
        for(int x = 16; x < 240; x += 8) {
          int lx = x + (int)ppu->bgLayer[2].hScroll;
          int ly = y + (int)ppu->bgLayer[2].vScroll;
          uint16_t px = ppu_getPixelForBgLayer(ppu, lx, ly, 2, false);
          if(px == 0) px = ppu_getPixelForBgLayer(ppu, lx, ly, 2, true);
          if(px == 0) continue;
          uint16_t c = ppu->cgram[px & 0xff];
          uint8_t r = (uint8_t)(c & 0x1f);
          uint8_t g = (uint8_t)((c >> 5) & 0x1f);
          uint8_t b = (uint8_t)((c >> 10) & 0x1f);
          if(r == ppu->wideUiBgR && g == ppu->wideUiBgG &&
             b == ppu->wideUiBgB) continue;
          nonFill++;
        }
        if(nonFill >= 20) ppu->wideKeepPanelUI = true;
      }
    }
  }

  // Confirm the streamed VRAM world window still matches the WRAM field maps.
  // During blank/transition states the game clears or rebuilds VRAM first, so
  // the wide map path must fall back to native VRAM/backdrop (pure black).
  if(ram && ppu->mode == 1 &&
     ppu->bgLayer[0].tilemapAdr == 0x7000 &&
     ppu->bgLayer[1].tilemapAdr == 0x7400) {
    /* The map is static within a frame even when scroll changes per line, so
     * validate once at the top of the frame rather than on every scanline. */
    if(line <= 1) {
      int tested = 0, matched = 0;
      int zeroSamples = 0, zeroMatched = 0;
      for(int layer = 0; layer < 2; layer++) {
        int scrollX = ppu->wideScrollX[layer], scrollY = ppu->wideScrollY[layer];
        int mapBase = (layer == 0) ? 0x4684 : 0x7684;
        /* Sample every visible tile of the native 32x28 window (a half tile in,
         * so edge tiles are represented too), not just a small top-left cluster. */
        for(int ty = 0; ty < 28; ty++) {
          for(int tx = 0; tx < 32; tx++) {
            /* Add half a tile so samples land inside visible tiles; sampling the
             * screen/tile boundary can hit partially visible edge tiles whose
             * VRAM entries are intentionally left stale by the streaming map
             * loader (e.g. fractional vertical scrolls in later areas). */
            int col = (scrollX + tx * 8 + 4) >> 3;
            int row = (scrollY + ty * 8 + 4) >> 3;
            if(col < 0 || col >= 96 || row < 0 || row >= 64) continue;
            const uint8_t* p = ram + mapBase + col * 128 + row * 2;
            uint16_t mapWord = (uint16_t)(p[0] | (p[1] << 8));
            uint16_t vramWord = ppu->vram[
              (ppu->bgLayer[layer].tilemapAdr +
               (uint16_t)(((row & 31) << 5) | (col & 31))) & 0x7fff];
            if(mapWord == 0) {
              zeroSamples++;
              if(vramWord == 0) zeroMatched++;
              continue;
            }
            tested++;
            if(vramWord == mapWord) matched++;
          }
        }
      }
      // Hysteresis: require 50% agreement to enter the wide-map path but only
      // leave it if agreement collapses below 25% (blank/transition state), so
      // partial streaming updates while moving cannot flicker the side columns.
      // Keep the previous state across frames for this to work. An
      // entirely blank WRAM field window means the game is tearing down the map
      // for a screen transition: invalidate immediately instead of preserving
      // the old map and drawing holes/stale border tiles.
      //
      // Re-entering also requires enough non-empty samples: while the next area
      // is still being streamed/built the map can be mostly zeros with just a
      // few matching edge tiles, which must not re-enable wide rendering early
      // (it caused partial-map flashes during SW screen exits).
      bool was_valid = ppu->wideWorldMapValid;
      int totalSamples = tested + zeroSamples;
      /* Normal dense rooms use the original 25% non-empty coverage with a 50%
       * match.  Sparse rooms (e.g. a narrow corridor against mostly black
       * backdrop) can legitimately cover far less of the native window; accept
       * them when enough non-empty tiles are present, nearly all non-empty
       * tiles match VRAM, and zero map tiles also agree with blank VRAM.  This
       * keeps partially streamed transitions from re-enabling the wide map
       * early while letting sparse rooms show completely without scrolling. */
      bool dense_ok = totalSamples > 0 && tested * 4 >= totalSamples &&
                      matched * 4 >= tested * 2;
      bool sparse_ok = tested >= 32 && matched * 10 >= tested * 9 &&
                       (matched + zeroMatched) * 10 >= totalSamples * 9;
      if(tested == 0)
        ppu->wideWorldMapValid = (zeroSamples > 0) ? false : was_valid;
      else if(was_valid)
        ppu->wideWorldMapValid = (matched * 4 >= tested);
      else
        ppu->wideWorldMapValid = dense_ok || sparse_ok;
    }
  } else {
    ppu->wideWorldMapValid = false;
  }
}

/* Wide viewport BG0/BG1 lookup. The game keeps the full 96x64 field map in
 * WRAM ($4684 BG0 / $7684 BG1, column-major: col*128 + row*2). The VRAM
 * tilemaps only hold the native 32x32 streaming window, so extra columns on
 * the sides are decoded directly from those buffers. */
static inline __attribute__((always_inline)) uint16_t ppu_getPixelForWideMapBgRaw(
    Ppu* ppu, int x, int y, int layer) {
  if(!ppu->snes || ppu->mode == 7 || ppu->mode == 5 || ppu->mode == 6) return 0;
  const uint8_t* ram = ppu->snes->ram;
  int sx = ppu->wideScrollX[layer] + x;
  int sy = ppu->wideScrollY[layer] + y;
  if(sx < 0 || sy < 0) return 0;
  int col = sx >> 3;
  int row = sy >> 3;
  if(col < 0 || col >= 96 || row < 0 || row >= 64) return 0;
  uint16_t tile;
  uint8_t bit = (uint8_t)(1u << layer);
  if((ppu->wideTileValidMask & bit) &&
     ppu->wideTileCol[layer] == col && ppu->wideTileRow[layer] == row) {
    tile = ppu->wideTileVal[layer];
  } else {
    int mapBase = (layer == 0) ? 0x4684 : 0x7684;
    const uint8_t* p = ram + mapBase + col * 128 + row * 2;
    tile = (uint16_t)(p[0] | (p[1] << 8));
    ppu->wideTileCol[layer] = col;
    ppu->wideTileRow[layer] = row;
    ppu->wideTileVal[layer] = tile;
    ppu->wideTileValidMask |= bit;
  }
  bool wideTiles = ppu->bgLayer[layer].bigTiles || ppu->mode == 5 || ppu->mode == 6;
  int px = ppu_decodeTilePixelRaw(ppu, layer, tile, sx, sy,
                                  bitDepthsPerMode[ppu->mode][layer], wideTiles);
  return px ? (uint16_t)(px | ((tile & 0x2000) ? 0x8000 : 0)) : 0;
}

static inline __attribute__((always_inline)) int ppu_getPixelForWideMapBg(
    Ppu* ppu, int x, int y, int layer, bool priority) {
  uint16_t packed = ppu_getPixelForWideMapBgRaw(ppu, x, y, layer);
  if(!packed) return 0;
  if((int)(packed >> 15) != (int)priority) return 0;
  return packed & 0x7fff;
}

/* Decode each active BG layer once per scanline for modes 0/1. */
static void ppu_renderBgLine(Ppu* ppu, int y) {
  int width = ppu->outputWidth;
  bool wide = ppu->wideEnabled;
  bool wideField = wide && ppu->wideWorldMapValid && !ppu->wideMenuUI;
  bool hudBarVisible = ppu_hudBarVisible(ppu);
  bool hudBarPresent = ppu_hudBarPresent(ppu);
  bool worldWideMap = wideField && ppu->mode == 1 &&
                      ppu->bgLayer[0].tilemapAdr == 0x7000 &&
                      ppu->bgLayer[1].tilemapAdr == 0x7400;
  uint8_t activeMask = ppu->lineMainBaseMask | ppu->lineMainWinMask |
                       ppu->lineSubBaseMask | ppu->lineSubWinMask;
  for(int layer = 0; layer < 4; layer++) {
    uint16_t* dst = ppu->bgLine[layer];
    if(!((activeMask >> layer) & 1)) {
      memset(dst, 0, (size_t)width * sizeof(uint16_t));
      continue;
    }
    BgLayer* bg = &ppu->bgLayer[layer];
    bool mosaic = bg->mosaicEnabled && ppu->mosaicSize > 1;
    for(int x = 0; x < width; x++) {
      int cx = wide ? x - PPU_WIDE_MARGIN : x;
      int lx = cx;
      int ly = y;
      if(mosaic) {
        lx -= lx % ppu->mosaicSize;
        ly -= (ly - ppu->mosaicStartLine) % ppu->mosaicSize;
      }
      uint16_t packed = 0;
      bool border = wideField && (cx < 8 || cx >= 248 || ly < 8 || ly >= 216);
      bool inCenter = cx >= 0 && cx < 256;
      /* Wide View popup text boxes: active left/right-anchored BG2 windows
       * are scaled down and anchored to the wide screen corners.  Blank each
       * centered native copy only where no other still-native window sits on
       * top; reconstruct the compact health bar from WRAM rather than the
       * possibly window-overwritten BG2 tilemap. */
      bool barCell = false;
      uint16_t barPacked = 0;
      bool barHide = false;
      bool popupHide = false;
      int popupDraw = -1;
      if(wideField && layer == 2) {
        if(hudBarVisible && hudBarPresent) {
          if(x >= 258 && y < 24)
            barCell = ppu_wideHudBarPixelRaw(ppu, x, y, layer, &barPacked);
          if(!barCell && x >= 200 && x < 296 && y >= 8 && y < 32 &&
             ppu_isHealthBarTile(ppu_bgTileEntry(ppu, 2, x - 48, y)))
            barHide = true;
        }
        for(int p = 0; p < ppu->widePopupCount; p++) {
          int dx0 = ppu->widePopupDstX[p];
          int dy0 = ppu->widePopupDstY[p];
          if(x >= dx0 && x < dx0 + ppu->widePopupDstW[p] &&
             y >= dy0 && y < dy0 + ppu->widePopupDstH[p]) {
            popupDraw = p; /* higher window handles draw on top */
          }
        }
        popupHide = ppuPopupOldHide(ppu, cx, y);
      }
      if(popupDraw >= 0) {
        int p = popupDraw;
        packed = ppu_getWidePopupRaw(ppu, p, x, y, layer);
      } else if(barCell) {
        packed = barPacked;
      } else if(barHide) {
        packed = 0;
      } else if(popupHide) {
        packed = 0;
      } else if(worldWideMap && (layer == 0 || layer == 1)) {
        packed = ppu_getPixelForWideMapBgRaw(ppu, cx, ly, layer);
      } else if(wide && !inCenter) {
        packed = 0;
      } else if(border && (layer == 0 || layer == 1)) {
        packed = ppu_getPixelForWideMapBgRaw(ppu, cx, ly, layer);
      } else if(wide && layer == 2 && inCenter && border) {
        packed = 0;
      } else {
        lx += bg->hScroll;
        ly += bg->vScroll;
        packed = ppu_getPixelForBgLayerRaw(ppu, lx & 0x3ff, ly & 0x3ff, layer);
      }
      dst[x] = packed;
    }
  }
}

static void ppu_calculateMode7Starts(Ppu* ppu, int y) {
  // expand 13-bit values to signed values
  int hScroll = ((int16_t) (ppu->m7matrix[6] << 3)) >> 3;
  int vScroll = ((int16_t) (ppu->m7matrix[7] << 3)) >> 3;
  int xCenter = ((int16_t) (ppu->m7matrix[4] << 3)) >> 3;
  int yCenter = ((int16_t) (ppu->m7matrix[5] << 3)) >> 3;
  // do calculation
  int clippedH = hScroll - xCenter;
  int clippedV = vScroll - yCenter;
  clippedH = (clippedH & 0x2000) ? (clippedH | ~1023) : (clippedH & 1023);
  clippedV = (clippedV & 0x2000) ? (clippedV | ~1023) : (clippedV & 1023);
  if(ppu->bgLayer[0].mosaicEnabled && ppu->mosaicSize > 1) {
    y -= (y - ppu->mosaicStartLine) % ppu->mosaicSize;
  }
  uint8_t ry = ppu->m7yFlip ? 255 - y : y;
  ppu->m7startX = (
    ((ppu->m7matrix[0] * clippedH) & ~63) +
    ((ppu->m7matrix[1] * ry) & ~63) +
    ((ppu->m7matrix[1] * clippedV) & ~63) +
    (xCenter << 8)
  );
  ppu->m7startY = (
    ((ppu->m7matrix[2] * clippedH) & ~63) +
    ((ppu->m7matrix[3] * ry) & ~63) +
    ((ppu->m7matrix[3] * clippedV) & ~63) +
    (yCenter << 8)
  );
}

static int ppu_getPixelForMode7(Ppu* ppu, int x, int layer, bool priority) {
  uint8_t rx = ppu->m7xFlip ? 255 - x : x;
  int xPos = (ppu->m7startX + ppu->m7matrix[0] * rx) >> 8;
  int yPos = (ppu->m7startY + ppu->m7matrix[2] * rx) >> 8;
  bool outsideMap = xPos < 0 || xPos >= 1024 || yPos < 0 || yPos >= 1024;
  xPos &= 0x3ff;
  yPos &= 0x3ff;
  if(!ppu->m7largeField) outsideMap = false;
  uint8_t tile = outsideMap ? 0 : ppu->vram[(yPos >> 3) * 128 + (xPos >> 3)] & 0xff;
  uint8_t pixel = outsideMap && !ppu->m7charFill ? 0 : ppu->vram[tile * 64 + (yPos & 7) * 8 + (xPos & 7)] >> 8;
  if(layer == 1) {
    if(((bool) (pixel & 0x80)) != priority) return 0;
    return pixel & 0x7f;
  }
  return pixel;
}

static bool ppu_getWindowState(Ppu* ppu, int layer, int x) {
  if(!ppu->windowLayer[layer].window1enabled && !ppu->windowLayer[layer].window2enabled) {
    return false;
  }
  if(ppu->windowLayer[layer].window1enabled && !ppu->windowLayer[layer].window2enabled) {
    bool test = x >= ppu->window1left && x <= ppu->window1right;
    return ppu->windowLayer[layer].window1inversed ? !test : test;
  }
  if(!ppu->windowLayer[layer].window1enabled && ppu->windowLayer[layer].window2enabled) {
    bool test = x >= ppu->window2left && x <= ppu->window2right;
    return ppu->windowLayer[layer].window2inversed ? !test : test;
  }
  bool test1 = x >= ppu->window1left && x <= ppu->window1right;
  bool test2 = x >= ppu->window2left && x <= ppu->window2right;
  if(ppu->windowLayer[layer].window1inversed) test1 = !test1;
  if(ppu->windowLayer[layer].window2inversed) test2 = !test2;
  switch(ppu->windowLayer[layer].maskLogic) {
    case 0: return test1 || test2;
    case 1: return test1 && test2;
    case 2: return test1 != test2;
    case 3: return test1 == test2;
  }
  return false;
}

static int ppu_spriteLogicalX(Ppu* ppu, int rawX) {
  if(!ppu->wideEnabled) return rawX > 255 ? rawX - 512 : rawX;
  // Normal OAM (native 8-bit X) is centered in the wide viewport. The extra
  // capacities use explicit 9-bit encodings:
  //   0..255   -> +48 centered native window (UI, portraits, cursor, center world)
  //   256..303 -> extra left logical 0..47
  //   304..351 -> extra right logical 304..351
  //   496..511 -> partially visible negative logical -16..-1
  if(rawX <= 255) return rawX + PPU_WIDE_MARGIN;
  if(rawX <= 303) return rawX - 256;
  if(rawX <= 351) return rawX;
  if(rawX >= 496) return rawX - 512;
  return PPU_WIDE_WIDTH; /* unused/unmapped: offscreen */
}

static void ppu_evaluateSprites(Ppu* ppu, int line) {
  // TODO: rectangular sprites, wierdness with sprites at -256
  uint8_t index = ppu->objPriority ? (ppu->oamAdr & 0xfe) : 0;
  int spritesFound = 0;
  int tilesFound = 0;
  uint8_t foundSprites[32] = {};
  // iterate over oam to find sprites in range
  for(int i = 0; i < 128; i++) {
    uint8_t y = ppu->oam[index] >> 8;
    // check if the sprite is on this line and get the sprite size
    uint8_t row = line - y;
    int spriteSize = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int spriteHeight = ppu->objInterlace ? spriteSize / 2 : spriteSize;
    if(row < spriteHeight) {
      // in y-range, get the x location, using the high bit as well
      int rawX = ppu->oam[index] & 0xff;
      rawX |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
      int x = ppu_spriteLogicalX(ppu, rawX);
      // if in x-range, record (wide viewport also accepts high-X sprites)
      if(x > -spriteSize && x < ppu->outputWidth) {
        // break if we found 32 sprites already
        spritesFound++;
        if(spritesFound > 32) {
          ppu->rangeOver = true;
          spritesFound = 32;
          break;
        }
        foundSprites[spritesFound - 1] = index;
      }
    }
    index += 2;
  }
  // iterate over found sprites backwards to fetch max 34 tile slivers
  for(int i = spritesFound; i > 0; i--) {
    index = foundSprites[i - 1];
    uint8_t y = ppu->oam[index] >> 8;
    uint8_t row = line - y;
    int spriteSize = spriteSizes[ppu->objSize][(ppu->highOam[index >> 3] >> ((index & 7) + 1)) & 1];
    int rawX = ppu->oam[index] & 0xff;
    rawX |= ((ppu->highOam[index >> 3] >> (index & 7)) & 1) << 8;
    int logicalX = ppu_spriteLogicalX(ppu, rawX);
    if(logicalX > -spriteSize && logicalX < ppu->outputWidth) {
      // update row according to obj-interlace
      if(ppu->objInterlace) row = row * 2 + (ppu->evenFrame ? 0 : 1);
      // get some data for the sprite and y-flip row if needed
      int tile = ppu->oam[index + 1] & 0xff;
      int palette = (ppu->oam[index + 1] & 0xe00) >> 9;
      bool hFlipped = ppu->oam[index + 1] & 0x4000;
      if(ppu->oam[index + 1] & 0x8000) row = spriteSize - 1 - row;
      // fetch all tiles in x-range
      for(int col = 0; col < spriteSize; col += 8) {
        if(col + logicalX > -8 && col + logicalX < ppu->outputWidth) {
          // break if we found > 34 8*1 slivers already
          tilesFound++;
          if(tilesFound > 34) {
            ppu->timeOver = true;
            break;
          }
          // figure out which tile this uses, looping within 16x16 pages, and get it's data
          int usedCol = hFlipped ? spriteSize - 1 - col : col;
          uint8_t usedTile = (((tile >> 4) + (row / 8)) << 4) | (((tile & 0xf) + (usedCol / 8)) & 0xf);
          uint16_t objAdr = (ppu->oam[index + 1] & 0x100) ? ppu->objTileAdr2 : ppu->objTileAdr1;
          uint16_t plane1 = ppu->vram[(objAdr + usedTile * 16 + (row & 0x7)) & 0x7fff];
          uint16_t plane2 = ppu->vram[(objAdr + usedTile * 16 + 8 + (row & 0x7)) & 0x7fff];
          // go over each pixel
          for(int px = 0; px < 8; px++) {
            int shift = hFlipped ? px : 7 - px;
            int pixel = (plane1 >> shift) & 1;
            pixel |= ((plane1 >> (8 + shift)) & 1) << 1;
            pixel |= ((plane2 >> shift) & 1) << 2;
            pixel |= ((plane2 >> (8 + shift)) & 1) << 3;
            // draw it in the buffer if there is a pixel here
            int screenCol = col + logicalX + px;
            if(pixel > 0 && screenCol >= 0 && screenCol < ppu->outputWidth) {
              ppu->objPixelBuffer[screenCol] = 0x80 + 16 * palette + pixel;
              ppu->objPriorityBuffer[screenCol] = (ppu->oam[index + 1] & 0x3000) >> 12;
            }
          }
        }
      }
      if(tilesFound > 34) break; // break out of sprite-loop if max tiles found
    }
  }
}

static uint16_t ppu_getVramRemap(Ppu* ppu) {
  uint16_t adr = ppu->vramPointer;
  switch(ppu->vramRemapMode) {
    case 0: return adr;
    case 1: return (adr & 0xff00) | ((adr & 0xe0) >> 5) | ((adr & 0x1f) << 3);
    case 2: return (adr & 0xfe00) | ((adr & 0x1c0) >> 6) | ((adr & 0x3f) << 3);
    case 3: return (adr & 0xfc00) | ((adr & 0x380) >> 7) | ((adr & 0x7f) << 3);
  }
  return adr;
}

uint8_t ppu_read(Ppu* ppu, uint8_t adr) {
  switch(adr) {
    case 0x04: case 0x14: case 0x24:
    case 0x05: case 0x15: case 0x25:
    case 0x06: case 0x16: case 0x26:
    case 0x08: case 0x18: case 0x28:
    case 0x09: case 0x19: case 0x29:
    case 0x0a: case 0x1a: case 0x2a: {
      return ppu->ppu1openBus;
    }
    case 0x34:
    case 0x35:
    case 0x36: {
      int result = ppu->m7matrix[0] * (ppu->m7matrix[1] >> 8);
      ppu->ppu1openBus = (result >> (8 * (adr - 0x34))) & 0xff;
      return ppu->ppu1openBus;
    }
    case 0x37: {
      // TODO: only when ppulatch is set
      ppu->hCount = ppu->snes->hPos / 4;
      ppu->vCount = ppu->snes->vPos;
      ppu->countersLatched = true;
      return ppu->snes->openBus;
    }
    case 0x38: {
      uint8_t ret = 0;
      if(ppu->oamInHigh) {
        ret = ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite];
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ret = ppu->oam[ppu->oamAdr] & 0xff;
        } else {
          ret = ppu->oam[ppu->oamAdr++] >> 8;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      ppu->ppu1openBus = ret;
      return ret;
    }
    case 0x39: {
      uint16_t val = ppu->vramReadBuffer;
      if(!ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val & 0xff;
      return val & 0xff;
    }
    case 0x3a: {
      uint16_t val = ppu->vramReadBuffer;
      if(ppu->vramIncrementOnHigh) {
        ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
        ppu->vramPointer += ppu->vramIncrement;
      }
      ppu->ppu1openBus = val >> 8;
      return val >> 8;
    }
    case 0x3b: {
      uint8_t ret = 0;
      if(!ppu->cgramSecondWrite) {
        ret = ppu->cgram[ppu->cgramPointer] & 0xff;
      } else {
        ret = ((ppu->cgram[ppu->cgramPointer++] >> 8) & 0x7f) | (ppu->ppu2openBus & 0x80);
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      ppu->ppu2openBus = ret;
      return ret;
    }
    case 0x3c: {
      uint8_t val = 0;
      if(ppu->hCountSecond) {
        val = ((ppu->hCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->hCount & 0xff;
      }
      ppu->hCountSecond = !ppu->hCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3d: {
      uint8_t val = 0;
      if(ppu->vCountSecond) {
        val = ((ppu->vCount >> 8) & 1) | (ppu->ppu2openBus & 0xfe);
      } else {
        val = ppu->vCount & 0xff;
      }
      ppu->vCountSecond = !ppu->vCountSecond;
      ppu->ppu2openBus = val;
      return val;
    }
    case 0x3e: {
      uint8_t val = 0x1; // ppu1 version (4 bit)
      val |= ppu->ppu1openBus & 0x10;
      val |= ppu->rangeOver << 6;
      val |= ppu->timeOver << 7;
      ppu->ppu1openBus = val;
      return val;
    }
    case 0x3f: {
      uint8_t val = 0x3; // ppu2 version (4 bit)
      val |= ppu->snes->palTiming << 4; // ntsc/pal
      val |= ppu->ppu2openBus & 0x20;
      val |= ppu->countersLatched << 6;
      val |= ppu->evenFrame << 7;
      ppu->countersLatched = false; // TODO: only when ppulatch is set
      ppu->hCountSecond = false;
      ppu->vCountSecond = false;
      ppu->ppu2openBus = val;
      return val;
    }
    default: {
      return ppu->snes->openBus;
    }
  }
}

void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val) {
  switch(adr) {
    case 0x00: {
      // TODO: oam address reset when written on first line of vblank, (and when forced blank is disabled?)
      ppu->brightness = val & 0xf;
      ppu->forcedBlank = val & 0x80;
      break;
    }
    case 0x01: {
      ppu->objSize = val >> 5;
      ppu->objTileAdr1 = (val & 7) << 13;
      ppu->objTileAdr2 = ppu->objTileAdr1 + (((val & 0x18) + 8) << 9);
      break;
    }
    case 0x02: {
      ppu->oamAdr = val;
      ppu->oamAdrWritten = ppu->oamAdr;
      ppu->oamInHigh = ppu->oamInHighWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x03: {
      ppu->objPriority = val & 0x80;
      ppu->oamInHigh = val & 1;
      ppu->oamInHighWritten = ppu->oamInHigh;
      ppu->oamAdr = ppu->oamAdrWritten;
      ppu->oamSecondWrite = false;
      break;
    }
    case 0x04: {
      if(ppu->oamInHigh) {
        ppu->highOam[((ppu->oamAdr & 0xf) << 1) | ppu->oamSecondWrite] = val;
        if(ppu->oamSecondWrite) {
          ppu->oamAdr++;
          if(ppu->oamAdr == 0) ppu->oamInHigh = false;
        }
      } else {
        if(!ppu->oamSecondWrite) {
          ppu->oamBuffer = val;
        } else {
          ppu->oam[ppu->oamAdr++] = (val << 8) | ppu->oamBuffer;
          if(ppu->oamAdr == 0) ppu->oamInHigh = true;
        }
      }
      ppu->oamSecondWrite = !ppu->oamSecondWrite;
      break;
    }
    case 0x05: {
      ppu->mode = val & 0x7;
      ppu->bg3priority = val & 0x8;
      ppu->bgLayer[0].bigTiles = val & 0x10;
      ppu->bgLayer[1].bigTiles = val & 0x20;
      ppu->bgLayer[2].bigTiles = val & 0x40;
      ppu->bgLayer[3].bigTiles = val & 0x80;
      break;
    }
    case 0x06: {
      // TODO: mosaic line reset specifics
      ppu->bgLayer[0].mosaicEnabled = val & 0x1;
      ppu->bgLayer[1].mosaicEnabled = val & 0x2;
      ppu->bgLayer[2].mosaicEnabled = val & 0x4;
      ppu->bgLayer[3].mosaicEnabled = val & 0x8;
      ppu->mosaicSize = (val >> 4) + 1;
      ppu->mosaicStartLine = ppu->snes->vPos;
      break;
    }
    case 0x07:
    case 0x08:
    case 0x09:
    case 0x0a: {
      ppu->bgLayer[adr - 7].tilemapWider = val & 0x1;
      ppu->bgLayer[adr - 7].tilemapHigher = val & 0x2;
      ppu->bgLayer[adr - 7].tilemapAdr = (val & 0xfc) << 8;
      break;
    }
    case 0x0b: {
      ppu->bgLayer[0].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[1].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0c: {
      ppu->bgLayer[2].tileAdr = (val & 0xf) << 12;
      ppu->bgLayer[3].tileAdr = (val & 0xf0) << 8;
      break;
    }
    case 0x0d: {
      ppu->m7matrix[6] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-HOFS
    }
    case 0x0f:
    case 0x11:
    case 0x13: {
      ppu->bgLayer[(adr - 0xd) / 2].hScroll = ((val << 8) | (ppu->scrollPrev & 0xf8) | (ppu->scrollPrev2 & 0x7)) & 0x3ff;
      ppu->scrollPrev = val;
      ppu->scrollPrev2 = val;
      break;
    }
    case 0x0e: {
      ppu->m7matrix[7] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      // fallthrough to normal layer BG-VOFS
    }
    case 0x10:
    case 0x12:
    case 0x14: {
      ppu->bgLayer[(adr - 0xe) / 2].vScroll = ((val << 8) | ppu->scrollPrev) & 0x3ff;
      ppu->scrollPrev = val;
      break;
    }
    case 0x15: {
      if((val & 3) == 0) {
        ppu->vramIncrement = 1;
      } else if((val & 3) == 1) {
        ppu->vramIncrement = 32;
      } else {
        ppu->vramIncrement = 128;
      }
      ppu->vramRemapMode = (val & 0xc) >> 2;
      ppu->vramIncrementOnHigh = val & 0x80;
      break;
    }
    case 0x16: {
      ppu->vramPointer = (ppu->vramPointer & 0xff00) | val;
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x17: {
      ppu->vramPointer = (ppu->vramPointer & 0x00ff) | (val << 8);
      ppu->vramReadBuffer = ppu->vram[ppu_getVramRemap(ppu) & 0x7fff];
      break;
    }
    case 0x18: {
      // TODO: vram access during rendering (also cgram and oam)
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0xff00) | val;
      if(!ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x19: {
      uint16_t vramAdr = ppu_getVramRemap(ppu);
      ppu->vram[vramAdr & 0x7fff] = (ppu->vram[vramAdr & 0x7fff] & 0x00ff) | (val << 8);
      if(ppu->vramIncrementOnHigh) ppu->vramPointer += ppu->vramIncrement;
      break;
    }
    case 0x1a: {
      ppu->m7largeField = val & 0x80;
      ppu->m7charFill = val & 0x40;
      ppu->m7yFlip = val & 0x2;
      ppu->m7xFlip = val & 0x1;
      break;
    }
    case 0x1b:
    case 0x1c:
    case 0x1d:
    case 0x1e: {
      ppu->m7matrix[adr - 0x1b] = (val << 8) | ppu->m7prev;
      ppu->m7prev = val;
      break;
    }
    case 0x1f:
    case 0x20: {
      ppu->m7matrix[adr - 0x1b] = ((val << 8) | ppu->m7prev) & 0x1fff;
      ppu->m7prev = val;
      break;
    }
    case 0x21: {
      ppu->cgramPointer = val;
      ppu->cgramSecondWrite = false;
      break;
    }
    case 0x22: {
      if(!ppu->cgramSecondWrite) {
        ppu->cgramBuffer = val;
      } else {
        ppu->cgram[ppu->cgramPointer++] = (val << 8) | ppu->cgramBuffer;
      }
      ppu->cgramSecondWrite = !ppu->cgramSecondWrite;
      break;
    }
    case 0x23:
    case 0x24:
    case 0x25: {
      ppu->windowLayer[(adr - 0x23) * 2].window1inversed = val & 0x1;
      ppu->windowLayer[(adr - 0x23) * 2].window1enabled = val & 0x2;
      ppu->windowLayer[(adr - 0x23) * 2].window2inversed = val & 0x4;
      ppu->windowLayer[(adr - 0x23) * 2].window2enabled = val & 0x8;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1inversed = val & 0x10;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window1enabled = val & 0x20;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2inversed = val & 0x40;
      ppu->windowLayer[(adr - 0x23) * 2 + 1].window2enabled = val & 0x80;
      break;
    }
    case 0x26: {
      ppu->window1left = val;
      break;
    }
    case 0x27: {
      ppu->window1right = val;
      break;
    }
    case 0x28: {
      ppu->window2left = val;
      break;
    }
    case 0x29: {
      ppu->window2right = val;
      break;
    }
    case 0x2a: {
      ppu->windowLayer[0].maskLogic = val & 0x3;
      ppu->windowLayer[1].maskLogic = (val >> 2) & 0x3;
      ppu->windowLayer[2].maskLogic = (val >> 4) & 0x3;
      ppu->windowLayer[3].maskLogic = (val >> 6) & 0x3;
      break;
    }
    case 0x2b: {
      ppu->windowLayer[4].maskLogic = val & 0x3;
      ppu->windowLayer[5].maskLogic = (val >> 2) & 0x3;
      break;
    }
    case 0x2c: {
      ppu->layer[0].mainScreenEnabled = val & 0x1;
      ppu->layer[1].mainScreenEnabled = val & 0x2;
      ppu->layer[2].mainScreenEnabled = val & 0x4;
      ppu->layer[3].mainScreenEnabled = val & 0x8;
      ppu->layer[4].mainScreenEnabled = val & 0x10;
      break;
    }
    case 0x2d: {
      ppu->layer[0].subScreenEnabled = val & 0x1;
      ppu->layer[1].subScreenEnabled = val & 0x2;
      ppu->layer[2].subScreenEnabled = val & 0x4;
      ppu->layer[3].subScreenEnabled = val & 0x8;
      ppu->layer[4].subScreenEnabled = val & 0x10;
      break;
    }
    case 0x2e: {
      ppu->layer[0].mainScreenWindowed = val & 0x1;
      ppu->layer[1].mainScreenWindowed = val & 0x2;
      ppu->layer[2].mainScreenWindowed = val & 0x4;
      ppu->layer[3].mainScreenWindowed = val & 0x8;
      ppu->layer[4].mainScreenWindowed = val & 0x10;
      break;
    }
    case 0x2f: {
      ppu->layer[0].subScreenWindowed = val & 0x1;
      ppu->layer[1].subScreenWindowed = val & 0x2;
      ppu->layer[2].subScreenWindowed = val & 0x4;
      ppu->layer[3].subScreenWindowed = val & 0x8;
      ppu->layer[4].subScreenWindowed = val & 0x10;
      break;
    }
    case 0x30: {
      ppu->directColor = val & 0x1;
      ppu->addSubscreen = val & 0x2;
      ppu->preventMathMode = (val & 0x30) >> 4;
      ppu->clipMode = (val & 0xc0) >> 6;
      break;
    }
    case 0x31: {
      ppu->subtractColor = val & 0x80;
      ppu->halfColor = val & 0x40;
      for(int i = 0; i < 6; i++) {
        ppu->mathEnabled[i] = val & (1 << i);
      }
      break;
    }
    case 0x32: {
      if(val & 0x80) ppu->fixedColorB = val & 0x1f;
      if(val & 0x40) ppu->fixedColorG = val & 0x1f;
      if(val & 0x20) ppu->fixedColorR = val & 0x1f;
      break;
    }
    case 0x33: {
      ppu->interlace = val & 0x1;
      ppu->objInterlace = val & 0x2;
      ppu->overscan = val & 0x4;
      ppu->pseudoHires = val & 0x8;
      ppu->m7extBg = val & 0x40;
      break;
    }
    default: {
      break;
    }
  }
}

void ppu_putPixels(Ppu* ppu, uint8_t* pixels) {
  int stride = ppu->pixelStride;
  for(int y = 0; y < (ppu->frameOverscan ? 239 : 224); y++) {
    int dest = y * 2 + (ppu->frameOverscan ? 2 : 16);
    int y1 = y, y2 = y + 239;
    if(!ppu->frameInterlace) {
      y1 = y + (ppu->evenFrame ? 0 : 239);
      y2 = y1;
    }
    memcpy(pixels + (dest * stride), &ppu->pixelBuffer[y1 * stride], stride);
    memcpy(pixels + ((dest + 1) * stride), &ppu->pixelBuffer[y2 * stride], stride);
  }
  // clear top 2 lines, and following 14 and last 16 lines if not overscanning
  memset(pixels, 0, stride * 2);
  if(!ppu->frameOverscan) {
    memset(pixels + (2 * stride), 0, stride * 14);
    memset(pixels + (464 * stride), 0, stride * 16);
  }
}
