
#ifndef PPU_H
#define PPU_H

#include <stdint.h>
#include <stdbool.h>

/* Logical wide viewport: native 256 px stays centered, with 48 px of extra
 * world on each side (352x224 logical; 704x448 at the PPU's 2x output). */
#define PPU_WIDE_MARGIN 48
#define PPU_WIDE_WIDTH  352
#define PPU_MAX_WIDTH   352
#define PPU_MAX_STRIDE  (PPU_MAX_WIDTH * 8)

typedef struct Ppu Ppu;

#include "snes.h"
#include "statehandler.h"

typedef struct BgLayer {
  uint16_t hScroll;
  uint16_t vScroll;
  bool tilemapWider;
  bool tilemapHigher;
  uint16_t tilemapAdr;
  uint16_t tileAdr;
  bool bigTiles;
  bool mosaicEnabled;
} BgLayer;

typedef struct Layer {
  bool mainScreenEnabled;
  bool subScreenEnabled;
  bool mainScreenWindowed;
  bool subScreenWindowed;
} Layer;

typedef struct WindowLayer {
  bool window1enabled;
  bool window2enabled;
  bool window1inversed;
  bool window2inversed;
  uint8_t maskLogic;
} WindowLayer;

typedef struct BgTileCache {
  bool valid;
  uint16_t tile;
  uint16_t tileAdr;
  uint8_t mode;
  uint8_t ybits;
  uint8_t bitDepth;
  uint16_t pixels[8];
} BgTileCache;

typedef struct BgRowCache {
  bool valid;
  bool lastAdrValid;
  bool wideTiles;
  bool wider;
  bool higher;
  bool bigTiles;
  uint16_t y;
  uint16_t tilemapAdr;
  uint8_t mode;
  uint8_t bitDepth;
  int tileBitsX;
  int tileHighBitX;
  int rowTerm;
  uint16_t lastTilemapAdr;
  uint16_t lastTile;
} BgRowCache;

struct Ppu {
  Snes* snes;
  // vram access
  uint16_t vram[0x8000];
  uint16_t vramPointer;
  bool vramIncrementOnHigh;
  uint16_t vramIncrement;
  uint8_t vramRemapMode;
  uint16_t vramReadBuffer;
  // cgram access
  uint16_t cgram[0x100];
  uint8_t cgramPointer;
  bool cgramSecondWrite;
  uint8_t cgramBuffer;
  // oam access
  uint16_t oam[0x100];
  uint8_t highOam[0x20];
  uint8_t oamAdr;
  uint8_t oamAdrWritten;
  bool oamInHigh;
  bool oamInHighWritten;
  bool oamSecondWrite;
  uint8_t oamBuffer;
  // object/sprites
  bool objPriority;
  uint16_t objTileAdr1;
  uint16_t objTileAdr2;
  uint8_t objSize;
  uint8_t objPixelBuffer[PPU_MAX_WIDTH]; // line buffers
  uint8_t objPriorityBuffer[PPU_MAX_WIDTH];
  bool timeOver;
  bool rangeOver;
  bool objInterlace;
  // background layers
  BgLayer bgLayer[4];
  uint8_t scrollPrev;
  uint8_t scrollPrev2;
  uint8_t mosaicSize;
  uint8_t mosaicStartLine;
  // layers
  Layer layer[5];
  // mode 7
  int16_t m7matrix[8]; // a, b, c, d, x, y, h, v
  uint8_t m7prev;
  bool m7largeField;
  bool m7charFill;
  bool m7xFlip;
  bool m7yFlip;
  bool m7extBg;
  // mode 7 internal
  int32_t m7startX;
  int32_t m7startY;
  // windows
  WindowLayer windowLayer[6];
  uint8_t window1left;
  uint8_t window1right;
  uint8_t window2left;
  uint8_t window2right;
  // color math
  uint8_t clipMode;
  uint8_t preventMathMode;
  bool addSubscreen;
  bool subtractColor;
  bool halfColor;
  bool mathEnabled[6];
  uint8_t fixedColorR;
  uint8_t fixedColorG;
  uint8_t fixedColorB;
  // settings
  bool forcedBlank;
  uint8_t brightness;
  uint8_t mode;
  bool bg3priority;
  bool evenFrame;
  bool pseudoHires;
  bool overscan;
  bool frameOverscan; // if we are overscanning this frame (determined at 0,225)
  bool interlace;
  bool frameInterlace; // if we are interlacing this frame (determined at start vblank)
  bool directColor;
  // latching
  uint16_t hCount;
  uint16_t vCount;
  bool hCountSecond;
  bool vCountSecond;
  bool countersLatched;
  uint8_t ppu1openBus;
  uint8_t ppu2openBus;
  // pixel buffer (xbgr)
  // times 2 for even and odd frame
  uint8_t pixelBuffer[PPU_MAX_WIDTH * 8 * 239 * 2];
  uint8_t pixelOutputFormat;
  // wide viewport state (not part of save-state serialization)
  bool wideMenuUI;    // BG3 covers the native screen (menu/panel UI)
  bool wideWorldMapValid; // visible VRAM world layers match WRAM field maps
  bool wideEnabled;
  int outputWidth;    // logical pixels: 256 native or 352 wide
  int pixelStride;    // bytes per framebuffer row (outputWidth * 8)
  // per-scanline derived masks (not serialized)
  uint8_t lineWinMask[6][(PPU_MAX_WIDTH + 7) / 8];
  uint8_t lineWinActive;     // bits 0..5: window1/2 enabled for layer
  uint8_t lineMainBaseMask;  // layers visible without window test
  uint8_t lineMainWinMask;   // layers visible only outside window
  uint8_t lineSubBaseMask;
  uint8_t lineSubWinMask;
  BgTileCache bgTileCache[4];
  BgRowCache bgRowCache[4];
  // wide-map per-line caches (not serialized)
  int wideScrollX[4];
  int wideScrollY[4];
  int wideTileCol[4];
  int wideTileRow[4];
  uint16_t wideTileVal[4];
  uint8_t wideTileValidMask;
  // per-scanline raw BG layer pixels (not serialized):
  // bit15 = tile priority, low bits = cgram/direct-color pixel, 0 = transparent
  uint16_t bgLine[4][PPU_MAX_WIDTH];
  bool bgLineValid;
  // wide UI panel background colour sampling (appended to preserve layout)
  bool wideUiBgValid;
  uint8_t wideUiBgR;
  uint8_t wideUiBgG;
  uint8_t wideUiBgB;
  // Scripted dialogue/choice panels keep their native inner border frame and
  // panel fill in Wide View instead of the black transition cleanup (appended).
  bool wideKeepPanelUI;
  // Wide View edge-anchored BG2 popup windows (not serialized).  The game
  // places transient text boxes at native left/right margins (target labels
  // ending at column 30; Examine/thought/prompt/notice boxes starting at
  // column 2, plus indented thought lines at columns 4..6).  Each active popup
  // is relocated by one wide margin: right-anchored boxes move right, all
  // left-side boxes move left.
#define PPU_WIDE_POPUP_MAX 16
  // Wide View popups keep their pixel-font text at native 1:1 resolution but
  // use a compact procedural border/padding so they are smaller than the
  // native boxes and anchor neatly to the screen corners.
#define PPU_WIDE_POPUP_BORDER 2
#define PPU_WIDE_POPUP_PAD_X 2
#define PPU_WIDE_POPUP_PAD_Y 2
#define PPU_WIDE_POPUP_MARGIN 8
  int widePopupCount;
  int widePopupX[PPU_WIDE_POPUP_MAX];
  int widePopupY[PPU_WIDE_POPUP_MAX];
  int widePopupW[PPU_WIDE_POPUP_MAX];
  int widePopupH[PPU_WIDE_POPUP_MAX];
  int widePopupDx[PPU_WIDE_POPUP_MAX];
  int widePopupDstX[PPU_WIDE_POPUP_MAX];
  int widePopupDstY[PPU_WIDE_POPUP_MAX];
  int widePopupDstW[PPU_WIDE_POPUP_MAX];
  int widePopupDstH[PPU_WIDE_POPUP_MAX];
  // Per-window tilemap parameters used to reconstruct each popup from its own
  // border/text tiles instead of the composited native BG2 tilemap (which can
  // contain another overlapping popup's pixels).
  uint16_t widePopupFlags[PPU_WIDE_POPUP_MAX];
  uint16_t widePopupTextStart[PPU_WIDE_POPUP_MAX];
  uint16_t widePopupTextLen[PPU_WIDE_POPUP_MAX];
  // All active BG2 window records (including boxes that stay at their native
  // centered position).  Relocated popups blank their old native copies only
  // where no other still-native window sits on top; this prevents a moved box
  // (e.g. a dialogue) from punching holes in a simultaneous centered choice
  // box.  Indexed by the game's 0..15 window handle.
  bool wideWindowActive[16];
  int wideWindowX[16];
  int wideWindowY[16];
  int wideWindowW[16];
  int wideWindowH[16];
  int wideWindowPopup[16];   // index into widePopup* arrays, or -1 if not relocated
  // Reconstructed native field health-bar tilemap cells (cols 19..30, rows
  // 1..3), built from the same WRAM values $81AEDB uses.  Wide View draws the
  // compact top-right bar from this instead of the live BG2 tilemap, which a
  // dialogue/choice window may have overwritten before it was relocated.
#define PPU_WIDE_HUD_BAR_COLS 12
#define PPU_WIDE_HUD_BAR_ROWS 3
  uint16_t wideHudBarTiles[PPU_WIDE_HUD_BAR_ROWS * PPU_WIDE_HUD_BAR_COLS];
};

enum { ppu_pixelOutputFormatXBGR = 0, ppu_pixelOutputFormatBGRX = 1 };

Ppu* ppu_init(Snes* snes);
void ppu_free(Ppu* ppu);
void ppu_reset(Ppu* ppu);
void ppu_handleState(Ppu* ppu, StateHandler* sh);
bool ppu_checkOverscan(Ppu* ppu);
void ppu_handleVblank(Ppu* ppu);
void ppu_handleFrameStart(Ppu* ppu);
void ppu_runLine(Ppu* ppu, int line);
uint8_t ppu_read(Ppu* ppu, uint8_t adr);
void ppu_write(Ppu* ppu, uint8_t adr, uint8_t val);
void ppu_putPixels(Ppu* ppu, uint8_t* pixels);
void ppu_setPixelOutputFormat(Ppu* ppu, int pixelOutputFormat);
void ppu_setWideView(Ppu* ppu, bool enabled);
bool ppu_wideViewEnabled(Ppu* ppu);

#endif
