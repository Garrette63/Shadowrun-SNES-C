/*
 * snesrecomp — SNES Hardware Backend Library
 * https://github.com/sp00nznet/snesrecomp
 *
 * Drop-in SNES hardware for your static recompilation project.
 * Self-contained in-tree native hardware layer: PPU rendering, SPC700/S-DSP
 * audio, DMA/HDMA, Mode 7, joypad and cartridge mapping. You bring the
 * recompiled game code, we bring the hardware.
 *
 * Usage:
 *   #include <snesrecomp/snesrecomp.h>
 *
 *   snesrecomp_init("My SNES Recomp", 3);
 *   snesrecomp_load_rom("game.sfc");
 *   while (running) {
 *       // your recompiled game frame logic here
 *       bus_write8(0x00, 0x2100, value);  // writes hit real PPU
 *       snesrecomp_begin_frame();
 *       // ... run recompiled functions ...
 *       snesrecomp_end_frame();           // renders + presents
 *   }
 *   snesrecomp_shutdown();
 */

#ifndef SNESRECOMP_H
#define SNESRECOMP_H

#include "cpu.h"
#include "cpu_ops.h"
#include "bus.h"
#include "func_table.h"
#include "recomp_patch.h"
#include "platform.h"
#include "input.h"
#include "log.h"
#include "savestate.h"
#include "rom_data.h"

#include <stdbool.h>
#include <stddef.h>

/*
 * Consume the shared recomp CLI flags from argv and return the new argc:
 *   --headless          render offscreen: no window, no audio, no pacing
 *   --record out.mp4    pipe frames to ffmpeg (implies --headless)
 * Call before snesrecomp_init. Remaining args keep their order.
 */
int snesrecomp_parse_args(int argc, char **argv);

/*
 * Initialize all SNES hardware subsystems and the SDL2 platform layer.
 * Call this once at startup before anything else.
 *
 * window_title: displayed in the SDL2 window title bar
 * scale:        integer scale factor (e.g. 3 = 768x672 window)
 */
bool snesrecomp_init(const char *window_title, int scale);

/* Load a ROM file (.sfc / .smc), or the extracted-data package when present.
 * Extraction is preferred unless SMK_USE_ROM=1 is set; an explicit ROM path is
 * used as the fallback.  Handles copier headers, LoROM/HiROM/ExHiROM and
 * PAL/NTSC region detection automatically.  Returns true on success. */
bool snesrecomp_load_rom(const char *path);

/* Reassemble and load the extracted-data package in extracted_data/.  Returns
 * false (without aborting) when the package is absent or fails its checksum. */
bool snesrecomp_load_extracted_data(void);

/* Extract the selected ROM file into extracted_data/ (bank files + manifest).
 * Does not disturb an already-running machine; startup reloads afterwards.
 * `message` receives a short status/error string. */
bool snesrecomp_extract_rom_data(const char *rom_path,
                                 char *message, size_t message_size);

/* True once snesrecomp_load_rom() / snesrecomp_load_extracted_data() loaded
 * cartridge data into the SNES machine. */
bool snesrecomp_rom_loaded(void);

/* Show the startup launcher screen. Returns false if the user chose Quit.
 * Headless/scripted runs skip the launcher and return true. */
bool snesrecomp_show_launcher(void);

/*
 * Call at the start of each frame before running recompiled game code.
 * Polls input, updates joypad auto-read, and prepares the frame.
 * Returns false if the user requested quit (window close / Escape).
 */
bool snesrecomp_begin_frame(void);

/*
 * Call at the end of each frame after running recompiled game code.
 * Renders all PPU scanlines, extracts audio samples, presents the
 * framebuffer via SDL2, and syncs to ~60 Hz NTSC timing.
 */
void snesrecomp_end_frame(void);

/*
 * Native frame path — drives the native hardware layer through one frame:
 * recompiled 65816 threads, per-scanline PPU/HDMA timing, interrupts and APU.
 * The old genuine-CPU frame-emulation path has been removed.
 * begin polls input (returns false on quit); end runs the native frame and
 * presents it.
 */
bool snesrecomp_realframe_begin(void);
void snesrecomp_realframe_end(void);

/*
 * Active picture region within the framebuffer (excludes the black overscan
 * bands). Native mode is 512x478 (256x224 logical at 2x); Wide View is
 * 704x478 (352x224 logical at 2x, native screen centered with 48 extra
 * world pixels on each side). The platform crops to this region.
 */
void snesrecomp_active_video_rect(int *x, int *y, int *w, int *h);

/* Logical widescreen option: extra world columns on both sides of the native
 * 256-pixel viewport. Does not affect save-state layout. */
void snesrecomp_set_wide_view(bool enabled);
bool snesrecomp_wide_view_enabled(void);
/* Cursor sprite (OAM entry 0) wide-X override. */
void snesrecomp_set_sprite0_oam_x(uint8_t low, bool high);
/* Wide-view transition accelerator: true for alternating frame-waits while
 * the PPU is mid-fade or forced-blank, so screen transitions/loads run ~2x. */
bool snesrecomp_wide_transition_skip(void);

/* Current framebuffer width in pixels (512 native or 704 wide) and height
 * (478). Use this as the row stride for snesrecomp_get_framebuffer(). */
int snesrecomp_framebuffer_width(void);
int snesrecomp_framebuffer_height(void);

/* Reset / save-state controls (menu File -> New / Save / Load). reset()
 * hard-resets the native hardware layer; save/load_state serialize WRAM,
 * PPU/APU/DMA/input registers and cartridge state to/from a file. */
void snesrecomp_reset(void);
bool snesrecomp_save_state(const char *path);
bool snesrecomp_load_state(const char *path);

/* Save/load system: 10 free slots (0..9) plus 3 cycling quick slots (10..12).
 * Each slot writes <save_dir>/slot_NN.state/.png/_thumb.bmp or the equivalent
 * <save_dir>/quick_NN.* files (current game screen plus menu preview). Live
 * play stores saves only in <game_dir>/saves/; the previous copy of each slot
 * is kept under <save_dir>/backups/ and used as a fallback if a primary state
 * is unreadable. In native mode the state also snapshots the native thread
 * contexts. */
bool snesrecomp_save_slot(int slot);
bool snesrecomp_load_slot(int slot);

/* Rotating quick save/load (F5/F9): quick_save fills quick slots 1-2-3 and
 * then cycles back to 1, returning the 1-based quick slot number or -1.
 * quick_load loads the most recently written quick slot and returns its
 * 1-based number or -1. */
int snesrecomp_quick_save(void);
int snesrecomp_quick_load(void);

/* FNV-1a hash of WRAM (netplay desync detection / lockstep verification). */
uint32_t snesrecomp_wram_checksum(void);

/*
 * Trigger VBlank processing — NMI flag, PPU vblank handling.
 * Call this when your recompiled code reaches the NMI/VBlank point.
 */
void snesrecomp_trigger_vblank(void);

/*
 * Get a pointer to the rendered framebuffer (512x478 RGBX8888).
 * Valid after snesrecomp_end_frame().
 */
const uint8_t *snesrecomp_get_framebuffer(void);

/*
 * Audio samples from the most recently completed frame.
 * Interleaved signed 16-bit stereo; sample_count is total int16 values
 * (2 per stereo frame).
 */
const int16_t *snesrecomp_get_audio_samples(int *sample_count);

/*
 * Read a VRAM word at the given word address (0-32767).
 */
uint16_t snesrecomp_read_vram(uint16_t word_addr);

/*
 * Write a VRAM word at the given word address (0-32767) without touching the
 * PPU's VRAM address/increment registers. Used by host-side overlays that
 * refresh reserved VRAM regions while game code may be mid-transfer.
 */
void snesrecomp_write_vram(uint16_t word_addr, uint16_t value);

/*
 * Dump PPU diagnostic info to a file. For debugging rendering issues.
 */
void snesrecomp_dump_ppu(const char *filepath);

/*
 * Dump a compact binary snapshot of guest WRAM + VRAM for lockstep
 * divergence analysis (see tools/diff_snapshots.py). Used to compare a
 * pure-interpreter reference run against a recompiled run frame-by-frame.
 */
void snesrecomp_dump_snapshot(const char *filepath);

/*
 * Clean shutdown — frees all SNES hardware and closes SDL2.
 */
void snesrecomp_shutdown(void);

#endif /* SNESRECOMP_H */
