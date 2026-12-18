/*
 * snesrecomp core lifecycle — init, frame, shutdown.
 *
 * This is the glue that ties snesrecomp's in-tree native SNES hardware layer
 * (WRAM/VRAM/CGRAM/OAM, PPU, DMA/HDMA, APU, joypad, cartridge) to the
 * recompiled 65816 CPU state and the SDL2 platform layer.
 */

#include "snesrecomp/snesrecomp.h"
#include "snesrecomp/platform.h"
#include "snesrecomp/mp_session.h"
#include "snes.h"
#include "ppu.h"
#include "apu.h"
#include "input.h"
#include "stb_image_write.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <io.h>
#define SLOT_FSYNC(f) _commit(_fileno(f))
#else
#include <unistd.h>
#define SLOT_FSYNC(f) fsync(fileno(f))
#endif

/* Native SNES hardware instance (no emulator core is linked) */
Snes *g_snesrecomp_snes = NULL;
static bool s_rom_loaded = false;

/* Max framebuffer width is 704 pixels (352 logical at 2x) for Wide View. */
static uint8_t s_pixel_buf[704 * 480 * 4];
static bool s_wide_view = false;

/* Wide View transition blackout state. Kept separate from the PPU hysteresis
 * so a sparse/invalid map on a stable non-transition screen cannot leave the
 * picture black forever: blackout only starts on a valid->invalid field-map
 * edge and is always cleared when the next map/screen is ready or the fade-in
 * begins. */
static bool s_wide_blackout = false;
static bool s_wide_prev_map_valid = false;
static bool s_wide_saw_blank = false;
static int  s_wide_blackout_frames = 0;

static void snesrecomp_reset_wide_transition_state(void) {
    s_wide_blackout = false;
    s_wide_prev_map_valid = false;
    s_wide_saw_blank = false;
    s_wide_blackout_frames = 0;
    apu_setSuspended(false);
}

/* Audio sample buffer (enough for one frame at 32040 Hz / 60 fps) */
#define SAMPLES_PER_FRAME 534
static int16_t s_audio_buf[SAMPLES_PER_FRAME * 2]; /* stereo */

Snes *snesrecomp_get_snes(void) {
    return g_snesrecomp_snes;
}

uint16_t snesrecomp_read_vram(uint16_t word_addr) {
    if (!g_snesrecomp_snes || !g_snesrecomp_snes->ppu) return 0;
    return g_snesrecomp_snes->ppu->vram[word_addr & 0x7FFF];
}

void snesrecomp_write_vram(uint16_t word_addr, uint16_t value) {
    if (!g_snesrecomp_snes || !g_snesrecomp_snes->ppu) return;
    g_snesrecomp_snes->ppu->vram[word_addr & 0x7FFF] = value;
}

/*
 * Dump a compact binary snapshot of guest state (WRAM + VRAM) for lockstep
 * divergence analysis. Modeled on the snesrev zelda3 verification harness:
 * run the same ROM under two execution paths (pure interpreter as the
 * ground-truth reference vs. recompiled functions), snapshot every frame,
 * and diff to find the first WRAM/VRAM address that diverges — i.e. the
 * first incorrect recompiled function.
 *
 * Format (little-endian, matches the x86 host):
 *   char  magic[8]  = "SMKSNAP2"
 *   u32   wram_size = 0x20000
 *   u32   vram_size = 0x10000   (bytes; 0x8000 words)
 *   u32   cgram_size = 0x200    (bytes; 0x100 words)
 *   u8    wram[wram_size]
 *   u8    vram[vram_size]       (raw uint16 array, low byte first)
 *   u8    cgram[cgram_size]     (raw uint16 array, low byte first)
 *
 * CGRAM is included because Mode-7 BG1 garbling can be a palette fault as
 * easily as a char-data fault; comparing both against a Mesen2 reference dump
 * (tools/mesen/dump_snapshot.lua emits this exact format) isolates which.
 * The diff tool still reads the older "SMKSNAP1" (no cgram) for back-compat.
 */
void snesrecomp_dump_snapshot(const char *filepath) {
    if (!g_snesrecomp_snes || !g_snesrecomp_snes->ppu) return;
    FILE *f = fopen(filepath, "wb");
    if (!f) {
        SR_LOG_ERROR("snesrecomp: failed to open snapshot '%s'", filepath);
        return;
    }
    const uint32_t wram_size = 0x20000;
    const uint32_t vram_size = 0x10000;  /* 0x8000 words * 2 bytes */
    const uint32_t cgram_size = 0x200;   /* 0x100 words * 2 bytes */
    fwrite("SMKSNAP2", 1, 8, f);
    fwrite(&wram_size, sizeof(uint32_t), 1, f);
    fwrite(&vram_size, sizeof(uint32_t), 1, f);
    fwrite(&cgram_size, sizeof(uint32_t), 1, f);
    fwrite(g_snesrecomp_snes->ram, 1, wram_size, f);
    fwrite(g_snesrecomp_snes->ppu->vram, 1, vram_size, f);
    fwrite(g_snesrecomp_snes->ppu->cgram, 1, cgram_size, f);
    fclose(f);
}

int snesrecomp_parse_args(int argc, char **argv) {
    snesrecomp_log_init(NULL);   /* install crash handlers before anything else */
    bool headless = false;
    const char *record = NULL;
    int out = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--headless")) headless = true;
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) { record = argv[++i]; headless = true; }
        else argv[out++] = argv[i];
    }
    if (headless) platform_set_headless(record);
    argv[out] = NULL;
    return out;
}

bool snesrecomp_init(const char *window_title, int scale) {
    snesrecomp_log_init(NULL);
    SR_LOG_INFO("snesrecomp: init (title='%s' scale=%d)",
                window_title ? window_title : "?", scale);

    /* Create the native hardware layer (PPU/APU/DMA/Cart/WRAM/input) */
    g_snesrecomp_snes = snes_init();
    if (!g_snesrecomp_snes) {
        SR_LOG_ERROR("snesrecomp: failed to create SNES instance");
        return false;
    }
    s_rom_loaded = false;
    s_wide_view = false;
    ppu_setWideView(g_snesrecomp_snes->ppu, false);

    /* Set pixel format to RGBX (matches SDL RGBX8888) */
    snes_setPixelFormat(g_snesrecomp_snes, pixelFormatRGBX);

    /* Point PPU pixel output at our buffer */
    snes_setPixels(g_snesrecomp_snes, s_pixel_buf);

    /* Initialize recomp CPU state */
    recomp_cpu_reset();

    /* Note: func_table_init() is intentionally NOT called here.
     * RECOMP_PATCH static constructors run before main() and populate the
     * dispatch table; init() would wipe them. The table is zero-initialized
     * by C static-storage semantics, so no explicit reset is needed.
     * Call func_table_init() yourself only if you need to clear the table. */

    /* Initialize SDL2 platform */
    if (!platform_init(window_title, scale)) {
        SR_LOG_ERROR("snesrecomp: failed to initialize platform");
        snes_free(g_snesrecomp_snes);
        g_snesrecomp_snes = NULL;
        return false;
    }

    printf("snesrecomp: initialized (native hardware layer)\n");
    return true;
}

bool snesrecomp_show_launcher(void) {
    return platform_show_launcher();
}

static bool load_rom_image(uint8_t *data, size_t size, const char *label) {
    if (!g_snesrecomp_snes) return false;
    bool ok = snes_loadRom(g_snesrecomp_snes, data, (int)size);
    if (!ok) {
        SR_LOG_ERROR("snesrecomp: native cartridge loader rejected ROM data: %s", label);
        return false;
    }
    /* Re-point pixel output (reset clears it) */
    snes_setPixels(g_snesrecomp_snes, s_pixel_buf);
    s_rom_loaded = true;
    SR_LOG_INFO("snesrecomp: ROM data loaded: %s (%zu bytes)", label, size);
    printf("snesrecomp: ROM loaded successfully\n");
    return true;
}

bool snesrecomp_rom_loaded(void) {
    return s_rom_loaded;
}

bool snesrecomp_load_extracted_data(void) {
    if (!g_snesrecomp_snes) return false;
    uint8_t *data = NULL;
    size_t size = 0;
    char msg[160];
    if (!snesrecomp_extracted_data_read(&data, &size, msg, sizeof(msg))) {
        SR_LOG_WARN("snesrecomp: extracted data unavailable: %s", msg);
        return false;
    }
    bool ok = load_rom_image(data, size, SNESRECOMP_EXTRACTED_DATA_DIR);
    free(data);
    return ok;
}

bool snesrecomp_extract_rom_data(const char *rom_path,
                                 char *message, size_t message_size) {
    return snesrecomp_extracted_data_extract(rom_path, message, message_size);
}

bool snesrecomp_load_rom(const char *path) {
    if (!g_snesrecomp_snes) return false;

    /* Prefer the extracted-data package so a fresh setup can run without the
     * original ROM file.  SMK_USE_ROM=1 forces the raw file for diagnostics. */
    const char *force_rom = getenv("SMK_USE_ROM");
    bool prefer_extracted = !force_rom || !*force_rom || !strcmp(force_rom, "0");
    if (prefer_extracted && snesrecomp_extracted_data_available()) {
        if (snesrecomp_load_extracted_data()) return true;
        SR_LOG_WARN("snesrecomp: extracted data failed; falling back to ROM file");
    }

    if (!path || !*path) {
        SR_LOG_ERROR("snesrecomp: no ROM file or extracted data available");
        return false;
    }

    /* Read ROM file into memory */
    FILE *f = fopen(path, "rb");
    if (!f) {
        SR_LOG_ERROR("snesrecomp: failed to open ROM: %s", path);
        return false;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) {
        fclose(f);
        SR_LOG_ERROR("snesrecomp: ROM file is empty: %s", path);
        return false;
    }

    uint8_t *data = malloc((size_t)size);
    if (!data) {
        SR_LOG_ERROR("snesrecomp: out of memory reading ROM (%ld bytes)", size);
        fclose(f);
        return false;
    }

    size_t read = fread(data, 1, (size_t)size, f);
    fclose(f);

    if ((long)read != size) {
        SR_LOG_ERROR("snesrecomp: failed to read ROM (%zu of %ld bytes)", read, size);
        free(data);
        return false;
    }

    /* Native cartridge loader handles header detection, mapping type and region. */
    bool ok = load_rom_image(data, (size_t)size, path);
    free(data);
    return ok;
}

/* Set by lockstep validation while a native body runs on a throwaway copy of
 * the machine: a frame presented there would advance the capture clock, the
 * mouse script and the host window for real. recomp_interp.c reads
 * g_recomp_frame_touched to mark the check as skipped. */
bool g_recomp_validating = false;
bool g_recomp_frame_touched = false;

bool snesrecomp_begin_frame(void) {
    if (g_recomp_validating) { g_recomp_frame_touched = true; return true; }
    /* Poll SDL events */
    if (!platform_poll_events()) {
        return false;
    }

    /* Update input and feed the native hardware layer */
    recomp_input_update();

    /* Perform the auto-joypad read that real hardware does each vblank.
     * snesrecomp bypasses the per-cycle CPU loop (where this would
     * normally fire), so the auto-read registers $4218-$421F would otherwise
     * never be populated and recompiled code would see no input. */
    if (g_snesrecomp_snes) snes_doAutoJoypad(g_snesrecomp_snes);

    return true;
}


/*
 * Deterministic headless capture — makes visual regressions reproducible
 * instead of racing a stopwatch against a live window.
 *
 *   SNESRECOMP_SHOT_FRAMES="120,300,600"  screenshot after those frame numbers
 *   SNESRECOMP_EXIT_FRAME=700             exit(0) once that frame has presented
 *
 * Frames are counted per presented frame, so the same build + ROM always
 * captures the same moment. Unset (the default) costs one getenv on frame 1.
 */
static void snesrecomp_capture_tick(void) {
    static int  s_frame_no   = 0;
    static int  s_parsed     = 0;
    static int  s_shots[32];
    static int  s_shot_count = 0;
    static long s_exit_frame = -1;

    if (!s_parsed) {
        s_parsed = 1;
        const char *f = getenv("SNESRECOMP_SHOT_FRAMES");
        if (f) {
            while (*f && s_shot_count < 32) {
                char *end;
                long v = strtol(f, &end, 10);
                if (end == f) break;
                s_shots[s_shot_count++] = (int)v;
                f = (*end == ',') ? end + 1 : end;
            }
        }
        const char *e = getenv("SNESRECOMP_EXIT_FRAME");
        if (e) s_exit_frame = strtol(e, NULL, 10);
    }
    if (!s_shot_count && s_exit_frame < 0) return;

    s_frame_no++;
    for (int i = 0; i < s_shot_count; i++) {
        if (s_shots[i] != s_frame_no) continue;
        platform_request_screenshot();
        /* SNESRECOMP_DUMP_PREFIX=ref -> ref_f000300.ppu.txt alongside the PNG,
         * so a recomp run and a real-frame run can be diffed at the same frame. */
        const char *pfx = getenv("SNESRECOMP_DUMP_PREFIX");
        if (pfx) {
            char path[512];
            snprintf(path, sizeof(path), "%s_f%06d.ppu.txt", pfx, s_frame_no);
            snesrecomp_dump_ppu(path);
            snprintf(path, sizeof(path), "%s_f%06d.snap", pfx, s_frame_no);
            snesrecomp_dump_snapshot(path);
        }
    }
    if (s_exit_frame >= 0 && s_frame_no >= s_exit_frame) {
        fprintf(stderr, "snesrecomp: exit frame %ld reached\n", s_exit_frame);
        platform_shutdown();
        exit(0);
    }
}

void snesrecomp_end_frame(void) {
    if (!g_snesrecomp_snes) return;
    if (g_recomp_validating) { g_recomp_frame_touched = true; return; }

    /* Start-of-frame PPU bookkeeping (toggles evenFrame, resets mosaic, etc.) */
    ppu_handleFrameStart(g_snesrecomp_snes->ppu);
    g_snesrecomp_snes->input2->scopeLatched = false; /* reset Super Scope latch for new frame */

    /* Initialize HDMA for this frame. snesrecomp renders scanlines manually and
     * never steps the per-cycle loop where HDMA normally runs, so
     * we drive it here (untimed). Without this, per-scanline register effects
     * (Mode-7 BGMODE switching, matrix updates, window/color raster effects)
     * never apply — e.g. SMK's track plane never enters Mode 7. */
    if (g_snesrecomp_snes->dma) dma_hdmaInitFrame(g_snesrecomp_snes->dma);

    /* Diagnostic: when SMK_HDMA_DEBUG is set, on the first Mode-7 frame report
     * which registers the active HDMA channels target and CGRAM before/after
     * the scanline loop. Used to confirm whether per-scanline HDMA clobbers the
     * Mode-7 palette (CGRAM). One-shot. */
    static int s_hdma_dbg_done = 0;
    int hdma_dbg = getenv("SMK_HDMA_DEBUG") && !s_hdma_dbg_done &&
                   g_snesrecomp_snes->ppu->mode == 7;
    if (hdma_dbg) {
        s_hdma_dbg_done = 1;
        fprintf(stderr, "[HDMA_DEBUG] mode=7 frame, active HDMA channels:\n");
        for (int c = 0; c < 8; c++) {
            if (g_snesrecomp_snes->dma->channel[c].hdmaActive)
                fprintf(stderr, "  ch%d -> $21%02X (mode=%d aBank=%02X aAdr=%04X)\n",
                        c, g_snesrecomp_snes->dma->channel[c].bAdr,
                        g_snesrecomp_snes->dma->channel[c].mode,
                        g_snesrecomp_snes->dma->channel[c].aBank,
                        g_snesrecomp_snes->dma->channel[c].aAdr);
        }
        fprintf(stderr, "  CGRAM[0..7] BEFORE scanline HDMA: ");
        for (int i = 0; i < 8; i++) fprintf(stderr, "%04X ", g_snesrecomp_snes->ppu->cgram[i]);
        fprintf(stderr, "\n");
    }

    /* Run all PPU scanlines for the frame */
    for (int line = 1; line <= 224; line++) {
        /* Apply this scanline's HDMA register writes before rendering it
         * (real hardware does HDMA during the preceding HBlank). */
        if (g_snesrecomp_snes->dma) dma_hdmaRunLine(g_snesrecomp_snes->dma);
        ppu_runLine(g_snesrecomp_snes->ppu, line);

        /*
         * Super Scope beam detection: when the PPU renders the scanline
         * the scope is aimed at, trigger a counter latch. This simulates
         * the photodiode firing when the CRT beam passes the target.
         * snes_runCycle() isn't used in recomp, so we do it here.
         */
        if (g_snesrecomp_snes->input2->type == inputDeviceSuperScope &&
            g_snesrecomp_snes->ppuLatch && !g_snesrecomp_snes->input2->scopeOffscreen &&
            !g_snesrecomp_snes->input2->scopeLatched) {
            uint16_t targetV = g_snesrecomp_snes->input2->scopeY + 1;
            if ((uint16_t)line == targetV) {
                g_snesrecomp_snes->ppu->hCount = g_snesrecomp_snes->input2->scopeX + 22;
                g_snesrecomp_snes->ppu->vCount = targetV;
                g_snesrecomp_snes->ppu->countersLatched = true;
                g_snesrecomp_snes->input2->scopeLatched = true;
            }
        }
    }
    ppu_handleVblank(g_snesrecomp_snes->ppu);

    if (hdma_dbg) {
        fprintf(stderr, "  CGRAM[0..7] AFTER  scanline HDMA: ");
        for (int i = 0; i < 8; i++) fprintf(stderr, "%04X ", g_snesrecomp_snes->ppu->cgram[i]);
        fprintf(stderr, "\n");
    }

    /* Copy rendered pixels from PPU internal buffer to output buffer */
    snes_setPixels(g_snesrecomp_snes, s_pixel_buf);

    /* Catch up APU audio and extract samples */
    int apu_cycles = (int)(g_snesrecomp_snes->palTiming ? 534 : 534);
    apu_runCycles(g_snesrecomp_snes->apu, apu_cycles * 32);
    snes_setSamples(g_snesrecomp_snes, s_audio_buf, SAMPLES_PER_FRAME);

    /* Queue audio before the vsync-blocking video present so the sound for
     * this frame starts playing while the renderer waits for the next vblank. */
    snesrecomp_capture_tick();
    platform_queue_audio(s_audio_buf, SAMPLES_PER_FRAME);
    platform_present_frame(s_pixel_buf);

    /* Frame sync */
    platform_frame_sync();
}

/* ---- Native frame path (no emulator CPU) ----
 * Drives the recompiled 65816 main/NMI threads and native hardware timing.
 * Mirrors begin_frame/end_frame so callers can use the strict native loop. */
/* Netplay per-frame orchestration (generic; menu starts/stops the session).
 * On the first connected frame the host sends its save-state and the client
 * loads it (so both share an identical starting point); thereafter each frame
 * exchanges the local pad for the remote's and feeds the synchronized pair to
 * controllers 1 (host) and 2 (client). Lockstep keeps the two deterministic
 * emulations in sync. */
static void snesrecomp_mp_update(void) {
    static bool synced = false;
    if (mp_get_state() != MP_CONNECTED) { synced = false; return; }
    if (!g_snesrecomp_snes) return;

    if (!synced) {
        if (mp_is_host()) {
            uint8_t *buf = (uint8_t *)malloc(1 << 20);
            if (buf) { int sz = snes_saveState(g_snesrecomp_snes, buf); mp_send_blob(buf, sz); free(buf); }
        } else {
            uint8_t *buf = NULL; int sz = 0;
            if (mp_recv_blob(&buf, &sz)) { snes_loadState(g_snesrecomp_snes, buf, sz); free(buf); }
        }
        synced = true;
    }

    /* The local player drives controller 1's bindings; route it to the right
     * port and take the remote's for the other. */
    uint16_t local = g_snesrecomp_snes->input1->currentState;
    uint16_t p1 = 0, p2 = 0;
    if (mp_exchange(local, &p1, &p2)) {
        g_snesrecomp_snes->input1->currentState = p1;
        g_snesrecomp_snes->input2->currentState = p2;
    }
}

bool snesrecomp_realframe_begin(void) {
    if (!platform_poll_events()) return false;
    recomp_input_update();
    snesrecomp_mp_update();   /* lockstep input exchange when a session is active */
    return true;
}

void snesrecomp_realframe_end(void) {
    if (!g_snesrecomp_snes) return;
    if (!recomp_native_mode()) {
        SR_LOG_FATAL("snesrecomp: only the native frame driver is supported");
        return;
    }
    /* Wide View transition fast-forward: while the PPU is fully black or
     * forced-blank (fades/loads between areas), run three emulated frames per
     * presented frame. In headless runs the APU advances with every frame (the
     * deterministic reference path). In live sessions the extra frames suspend
     * APU advancement and keep the first frame's audio samples, so loading is
     * 3x faster while music continues smoothly at normal real-time pacing. */
    int run_frames = 1;
    if (s_wide_view &&
        g_snesrecomp_snes->ppu && ppu_wideViewEnabled(g_snesrecomp_snes->ppu) &&
        (g_snesrecomp_snes->ppu->forcedBlank || g_snesrecomp_snes->ppu->brightness == 0)) {
        run_frames = 3;
    }
    bool headless = platform_is_headless();
    for (int i = 0; i < run_frames; i++) {
        bool suspend_apu = (!headless && i > 0);
        if (suspend_apu) apu_setSuspended(true);
        recomp_native_frame();
        if (suspend_apu) apu_setSuspended(false);
        snes_setPixels(g_snesrecomp_snes, s_pixel_buf);
        if (!suspend_apu)
            snes_setSamples(g_snesrecomp_snes, s_audio_buf, SAMPLES_PER_FRAME);
    }
    /* Once the field-map teardown starts, stop showing the stale native viewport
     * with missing wide columns. Black the whole game picture immediately, but
     * only for the transition itself: release the blackout as soon as the next
     * map validates, a menu/UI screen takes over, or the new screen begins its
     * fade-in (plus a timeout safety valve). */
    if (!s_wide_view || !g_snesrecomp_snes->ppu) {
        snesrecomp_reset_wide_transition_state();
    } else {
        Ppu *p = g_snesrecomp_snes->ppu;
        bool wide_on = ppu_wideViewEnabled(p);
        bool field_layout = wide_on && p->mode == 1 &&
                            p->bgLayer[0].tilemapAdr == 0x7000 &&
                            p->bgLayer[1].tilemapAdr == 0x7400;
        bool menu_ui = p->wideMenuUI;
        bool valid = p->wideWorldMapValid;
        bool blank = p->forcedBlank || p->brightness == 0;

        if (!s_wide_blackout) {
            /* Only enter blackout when a previously valid field map is torn
             * down for a transition; a permanently sparse/invalid map should
             * fall back to the native viewport, not leave the screen black. */
            if (field_layout && !menu_ui && s_wide_prev_map_valid && !valid) {
                s_wide_blackout = true;
                s_wide_blackout_frames = 0;
                s_wide_saw_blank = blank;
            }
        } else {
            s_wide_blackout_frames++;
            if (blank) s_wide_saw_blank = true;
            bool release = false;
            if (!wide_on || !field_layout || menu_ui) release = true;
            else if (valid) release = true;
            else if (s_wide_saw_blank && !p->forcedBlank && p->brightness > 0)
                release = true;   /* new area is fading in */
            else if (s_wide_blackout_frames > 300) release = true;
            if (release) {
                s_wide_blackout = false;
                s_wide_blackout_frames = 0;
                s_wide_saw_blank = false;
            }
        }
        s_wide_prev_map_valid = valid;
        if (s_wide_blackout)
            memset(s_pixel_buf, 0, sizeof(s_pixel_buf));
    }
    snesrecomp_capture_tick();
    platform_queue_audio(s_audio_buf, SAMPLES_PER_FRAME);
    platform_present_frame(s_pixel_buf);
    platform_frame_sync();
}

/* ---- Native machine controls (menu File -> New / Save / Load) ---- */

/* Hard reset — refills WRAM (0x55) and resets native hardware/input/PPU/APU state. */
void snesrecomp_reset(void) {
    if (g_snesrecomp_snes) snes_reset(g_snesrecomp_snes, true);
    snesrecomp_reset_wide_transition_state();
    platform_reset_speed();
}

/* Save the full machine state (native hardware state: WRAM/PPU/APU/DMA/regs) to a
 * file. */
bool snesrecomp_save_state(const char *path) {
    if (!g_snesrecomp_snes || !path) return false;
    uint8_t *buf = (uint8_t *)malloc(1 << 20);   /* 1 MB — ample for SNES state */
    if (!buf) return false;
    int size = snes_saveState(g_snesrecomp_snes, buf);
    bool ok = false;
    FILE *f = fopen(path, "wb");
    if (f) { ok = (int)fwrite(buf, 1, (size_t)size, f) == size; fclose(f); }
    free(buf);
    if (ok) {
        SR_LOG_INFO("state saved: %s (%d bytes)", path, size);
        printf("smk: saved state -> %s (%d bytes)\n", path, size);
    } else {
        SR_LOG_ERROR("state save failed: %s", path);
    }
    return ok;
}

/* Load a previously saved machine state. Validated by native_hw (id/version/cart
 * must match); ignored if no/invalid file. */
bool snesrecomp_load_state(const char *path) {
    if (!g_snesrecomp_snes || !path) return false;
    FILE *f = fopen(path, "rb");
    if (!f) { SR_LOG_WARN("state load: no save state at %s", path); return false; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    bool ok = false;
    if (sz > 0) {
        uint8_t *buf = (uint8_t *)malloc((size_t)sz);
        if (buf && fread(buf, 1, (size_t)sz, f) == (size_t)sz)
            ok = snes_loadState(g_snesrecomp_snes, buf, (int)sz);
        free(buf);
    }
    fclose(f);
    if (ok) {
        snesrecomp_reset_wide_transition_state();
        platform_reset_speed();
        SR_LOG_INFO("state loaded: %s", path);
        printf("smk: loaded state <- %s\n", path);
    } else {
        SR_LOG_ERROR("state load failed: %s (wrong ROM or corrupt?)", path);
    }
    return ok;
}

/* ---- Save slots: state container, screenshot, and menu thumbnail ---- */

#define SLOT_FILE_VERSION 1u
#define SLOT_SNES_MAX     (4u << 20)
#define SLOT_NATIVE_MAX   (16u << 20)

typedef struct SlotFileHeader {
    char magic[8];          /* "SRSLOT01" */
    uint32_t version;
    uint32_t header_size;
    uint32_t snes_size;
    uint32_t native_size;
    uint64_t build_hash;
} SlotFileHeader;

static void slot_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}
static void slot_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static bool slot_write_bmp24(const char *path, int w, int h,
                             const uint8_t *rgb) {
    if (!path || w <= 0 || h <= 0 || !rgb) return false;
    int row_stride = (w * 3 + 3) & ~3;
    if (row_stride > 1024) return false;
    uint32_t data_size = (uint32_t)row_stride * (uint32_t)h;
    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    slot_put_u32(hdr + 2, 54u + data_size);
    slot_put_u32(hdr + 10, 54u);
    slot_put_u32(hdr + 14, 40u);
    slot_put_u32(hdr + 18, (uint32_t)w);
    slot_put_u32(hdr + 22, (uint32_t)h);
    slot_put_u16(hdr + 26, 1);
    slot_put_u16(hdr + 28, 24);
    slot_put_u32(hdr + 34, data_size);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr);
    uint8_t row[1024];
    for (int y = h - 1; y >= 0 && ok; y--) {
        const uint8_t *src = rgb + (size_t)y * (size_t)w * 3;
        for (int x = 0; x < w; x++) {
            row[x * 3 + 0] = src[x * 3 + 2];
            row[x * 3 + 1] = src[x * 3 + 1];
            row[x * 3 + 2] = src[x * 3 + 0];
        }
        memset(row + w * 3, 0, (size_t)(row_stride - w * 3));
        ok = fwrite(row, 1, (size_t)row_stride, f) == (size_t)row_stride;
    }
    if (fclose(f) != 0) ok = false;
    return ok;
}

/* Save the active PPU frame as a full PNG plus a small BMP thumbnail for the
 * launcher menu. Pixel layout matches platform_sdl's headless capture:
 * bytes are X,B,G,R. Writes go to temporary files first and are renamed into
 * place only when both images were produced successfully. */
static bool slot_replace_file(const char *tmp, const char *final_path) {
#if defined(_WIN32)
    remove(final_path);
#endif
    if (rename(tmp, final_path) != 0) {
        remove(tmp);
        return false;
    }
    return true;
}

static bool slot_save_screenshots(const char *png_path, const char *thumb_path) {
    int rx, ry, rw, rh;
    snesrecomp_active_video_rect(&rx, &ry, &rw, &rh);
    int fbw = snesrecomp_framebuffer_width();
    if (rw <= 0 || rh <= 0 || rx < 0 || ry < 0 ||
        rx + rw > fbw || ry + rh > 480 || fbw > 704)
        return false;
    const uint8_t *src = s_pixel_buf + ((size_t)ry * fbw + rx) * 4;

    uint8_t *rgba = (uint8_t *)malloc((size_t)rw * (size_t)rh * 4);
    if (!rgba) return false;
    for (int y = 0; y < rh; y++) {
        for (int x = 0; x < rw; x++) {
            const uint8_t *p = src + ((size_t)y * fbw + x) * 4;
            uint8_t *q = rgba + ((size_t)y * rw + x) * 4;
            q[0] = p[3]; q[1] = p[2]; q[2] = p[1]; q[3] = 255;
        }
    }
    char png_tmp[600], thumb_tmp[600];
    int pn = snprintf(png_tmp, sizeof(png_tmp), "%s.tmp", png_path);
    int tn = snprintf(thumb_tmp, sizeof(thumb_tmp), "%s.tmp", thumb_path);
    int png_ok = pn > 0 && (size_t)pn < sizeof(png_tmp) &&
                 stbi_write_png(png_tmp, rw, rh, 4, rgba, rw * 4);
    free(rgba);
    if (!png_ok) { remove(png_tmp); return false; }

    const int tw = 160;
    int th = (rh * tw + rw / 2) / rw;
    if (th < 1) th = 1;
    uint8_t *rgb = (uint8_t *)malloc((size_t)tw * (size_t)th * 3);
    if (!rgb) { remove(png_tmp); return false; }
    for (int y = 0; y < th; y++) {
        int sy = (y * rh) / th;
        for (int x = 0; x < tw; x++) {
            int sx = (x * rw) / tw;
            const uint8_t *p = src + ((size_t)sy * fbw + sx) * 4;
            uint8_t *q = rgb + ((size_t)y * tw + x) * 3;
            q[0] = p[3]; q[1] = p[2]; q[2] = p[1];
        }
    }
    bool bmp_ok = tn > 0 && (size_t)tn < sizeof(thumb_tmp) &&
                  slot_write_bmp24(thumb_tmp, tw, th, rgb);
    free(rgb);
    if (!bmp_ok) { remove(png_tmp); return false; }
    if (!slot_replace_file(png_tmp, png_path)) {
        remove(thumb_tmp);
        return false;
    }
    if (!slot_replace_file(thumb_tmp, thumb_path)) return false;
    return true;
}

static bool slot_write_container(const char *path,
                                 const uint8_t *snes_buf, uint32_t snes_size,
                                 const uint8_t *native_buf, uint32_t native_size,
                                 uint64_t build_hash) {
    char tmp[600];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    SlotFileHeader hdr;
    memset(&hdr, 0, sizeof(hdr));
    memcpy(hdr.magic, "SRSLOT01", 8);
    hdr.version = SLOT_FILE_VERSION;
    hdr.header_size = (uint32_t)sizeof(hdr);
    hdr.snes_size = snes_size;
    hdr.native_size = native_size;
    hdr.build_hash = build_hash;
    bool ok = fwrite(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
              fwrite(snes_buf, 1, snes_size, f) == snes_size &&
              (!native_size ||
               fwrite(native_buf, 1, native_size, f) == native_size);
    if (ok && fflush(f) != 0) ok = false;
    if (ok && SLOT_FSYNC(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) {
        remove(tmp);
        return false;
    }
    return slot_replace_file(tmp, path);
}

static bool slot_read_container(const char *path,
                                uint8_t **snes_out, uint32_t *snes_size_out,
                                uint8_t **native_out, uint32_t *native_size_out,
                                uint64_t *build_hash_out) {
    *snes_out = NULL;
    *native_out = NULL;
    *snes_size_out = 0;
    *native_size_out = 0;
    *build_hash_out = 0;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    SlotFileHeader hdr;
    bool ok = fread(&hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
              memcmp(hdr.magic, "SRSLOT01", 8) == 0 &&
              hdr.version == SLOT_FILE_VERSION &&
              hdr.header_size == sizeof(hdr) &&
              hdr.snes_size > 0 && hdr.snes_size <= SLOT_SNES_MAX &&
              hdr.native_size <= SLOT_NATIVE_MAX;
    if (!ok) { fclose(f); return false; }
    uint8_t *snes = (uint8_t *)malloc(hdr.snes_size);
    uint8_t *native = hdr.native_size ? (uint8_t *)malloc(hdr.native_size) : NULL;
    ok = snes && (hdr.native_size == 0 || native) &&
         fread(snes, 1, hdr.snes_size, f) == hdr.snes_size &&
         (!hdr.native_size ||
          fread(native, 1, hdr.native_size, f) == hdr.native_size);
    fclose(f);
    if (!ok) {
        free(snes);
        free(native);
        return false;
    }
    *snes_out = snes;
    *native_out = native;
    *snes_size_out = hdr.snes_size;
    *native_size_out = hdr.native_size;
    *build_hash_out = hdr.build_hash;
    return true;
}

static bool slot_source_absent(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return true;
    fclose(f);
    return false;
}

static bool slot_copy_stream(const char *src, const char *dst_tmp) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst_tmp, "wb");
    if (!out) { fclose(in); return false; }
    bool ok = true;
    uint8_t buf[16384];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    if (ok && fflush(out) != 0) ok = false;
    if (ok && SLOT_FSYNC(out) != 0) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    return ok;
}

/* Keep one previous copy of each slot under <save_dir>/backups/. The state
 * backup is validated before it replaces the prior backup so a corrupt primary
 * can never clobber the last known-good generation. */
static bool slot_backup_file(const char *src, const char *dst) {
    if (!src || !dst || slot_source_absent(src)) return true;
    char tmp[600];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    if (!slot_copy_stream(src, tmp)) { remove(tmp); return false; }
    return slot_replace_file(tmp, dst);
}

static bool slot_backup_state_file(const char *src, const char *dst) {
    if (!src || !dst || slot_source_absent(src)) return true;
    char tmp[600];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    if (!slot_copy_stream(src, tmp)) {
        remove(tmp);
        SR_LOG_WARN("backup copy failed: %s -> %s", src, dst);
        return false;
    }
    uint8_t *snes = NULL, *native = NULL;
    uint32_t snes_size = 0, native_size = 0;
    uint64_t build_hash = 0;
    bool valid = slot_read_container(tmp, &snes, &snes_size, &native,
                                     &native_size, &build_hash);
    free(snes);
    free(native);
    if (!valid) {
        /* Current primary is corrupt: keep the older validated backup. */
        remove(tmp);
        SR_LOG_WARN("skipping corrupt primary backup: %s", src);
        return true;
    }
    return slot_replace_file(tmp, dst);
}

static void slot_log_name(int slot, char *out, size_t out_size) {
    if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE)
        snprintf(out, out_size, "quick slot %d",
                 slot - SNESRECOMP_QUICKSAVE_SLOT_BASE + 1);
    else
        snprintf(out, out_size, "slot %d", slot + 1);
}

bool snesrecomp_save_slot(int slot) {
    if (!g_snesrecomp_snes || slot < 0 ||
        slot >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
        return false;
    char rec_name[32];
    slot_log_name(slot, rec_name, sizeof(rec_name));
    char state_path[512], image_path[512], thumb_path[512];
    snesrecomp_savestate_slot_paths(slot, state_path, sizeof(state_path),
                                    image_path, sizeof(image_path),
                                    thumb_path, sizeof(thumb_path));
    if (!snesrecomp_savestate_ensure_dir()) {
        SR_LOG_ERROR("%s: cannot create %s", rec_name,
                     snesrecomp_savestate_dir());
        return false;
    }

    uint8_t *snes_buf = (uint8_t *)malloc(1u << 20);
    if (!snes_buf) return false;
    int snes_size = snes_saveState(g_snesrecomp_snes, snes_buf);
    if (snes_size <= 0) {
        SR_LOG_ERROR("%s: hardware state save failed", rec_name);
        free(snes_buf);
        return false;
    }

    uint8_t *native_buf = NULL;
    size_t native_size = 0;
    if (recomp_native_mode()) {
        if (!recomp_native_context_supported() ||
            !recomp_native_context_save(&native_buf, &native_size)) {
            SR_LOG_ERROR("%s: portable native context save failed", rec_name);
            free(snes_buf);
            return false;
        }
    }

    /* Portable native contexts carry stable SNES addresses/context ids only;
     * the executable build hash is deliberately not part of compatibility. */
    uint64_t build_hash = 0;
    char backup_state[512], backup_image[512], backup_thumb[512];
    snesrecomp_savestate_backup_paths(slot, backup_state,
                                      sizeof(backup_state),
                                      backup_image, sizeof(backup_image),
                                      backup_thumb, sizeof(backup_thumb));
    bool had_primary = !slot_source_absent(state_path);
    bool backup_ok =
        slot_backup_state_file(state_path, backup_state) &&
        slot_backup_file(image_path, backup_image) &&
        slot_backup_file(thumb_path, backup_thumb);
    if (!backup_ok) {
        SR_LOG_ERROR("%s: could not back up existing save before overwrite",
                     rec_name);
        free(snes_buf);
        free(native_buf);
        return false;
    }
    bool state_ok = slot_write_container(state_path, snes_buf,
                                         (uint32_t)snes_size, native_buf,
                                         (uint32_t)native_size, build_hash);
    free(snes_buf);
    free(native_buf);
    if (!state_ok) {
        SR_LOG_ERROR("%s: could not write %s", rec_name, state_path);
        return false;
    }
    if (!slot_save_screenshots(image_path, thumb_path)) {
        /* Screenshots are previews; the state is authoritative and must stay
         * saved even if image generation fails. */
        SR_LOG_WARN("%s: screenshot write failed (state saved)", rec_name);
    }
    if (!had_primary) {
        /* First save has no previous generation; still leave one backup copy
         * so every saved slot is recoverable from a primary-file failure. */
        if (!slot_backup_state_file(state_path, backup_state) ||
            !slot_backup_file(image_path, backup_image) ||
            !slot_backup_file(thumb_path, backup_thumb))
            SR_LOG_WARN("%s: could not create initial backup copy", rec_name);
    }
    if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE)
        snesrecomp_savestate_quick_mark_latest(
            slot - SNESRECOMP_QUICKSAVE_SLOT_BASE);
    SR_LOG_INFO("%s saved: %s (%d-byte SNES state, %zu-byte native context)",
                rec_name, state_path, snes_size, native_size);
    printf("smk: saved %s -> %s\n", rec_name, state_path);
    fflush(stdout);
    return true;
}

bool snesrecomp_load_slot(int slot) {
    if (!g_snesrecomp_snes || slot < 0 ||
        slot >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
        return false;
    char rec_name[32];
    slot_log_name(slot, rec_name, sizeof(rec_name));
    char state_path[512], image_path[512], thumb_path[512];
    snesrecomp_savestate_slot_paths(slot, state_path, sizeof(state_path),
                                    image_path, sizeof(image_path),
                                    thumb_path, sizeof(thumb_path));
    (void)image_path;
    (void)thumb_path;
    if (!snesrecomp_savestate_slot_exists(slot)) {
        SR_LOG_WARN("%s: no save state at %s", rec_name, state_path);
        return false;
    }

    uint8_t *snes_buf = NULL, *native_buf = NULL;
    uint32_t snes_size = 0, native_size = 0;
    uint64_t build_hash = 0;
    char backup_state[512];
    snesrecomp_savestate_backup_paths(slot, backup_state,
                                      sizeof(backup_state), NULL, 0, NULL, 0);
    const char *candidates[2] = { state_path, backup_state };
    const char *loaded_path = NULL;
    bool used_backup = false;
    for (int attempt = 0; attempt < 2 && !loaded_path; attempt++) {
        const char *cand = candidates[attempt];
        if (!slot_read_container(cand, &snes_buf, &snes_size,
                                 &native_buf, &native_size, &build_hash))
            continue;
        if ((native_size && !recomp_native_mode()) ||
            (!native_size && recomp_native_mode())) {
            SR_LOG_ERROR("%s: state mode mismatch in %s", rec_name, cand);
            free(snes_buf); free(native_buf);
            snes_buf = NULL; native_buf = NULL;
            continue;
        }
        if (native_size) {
            (void)build_hash;
            if (!recomp_native_context_validate(native_buf, native_size)) {
                SR_LOG_ERROR("%s: native context is invalid or corrupt in %s",
                             rec_name, cand);
                free(snes_buf); free(native_buf);
                snes_buf = NULL; native_buf = NULL;
                continue;
            }
        }
        loaded_path = cand;
        used_backup = (attempt == 1);
    }
    if (!loaded_path) {
        SR_LOG_ERROR("%s: invalid/corrupt state at %s (no usable backup)",
                     rec_name, state_path);
        return false;
    }
    if (used_backup)
        SR_LOG_WARN("%s: primary state unreadable; loading backup %s",
                    rec_name, backup_state);

    if (!snes_loadState(g_snesrecomp_snes, snes_buf, (int)snes_size)) {
        SR_LOG_ERROR("%s: SNES hardware state load failed (wrong ROM or corrupt?)",
                     rec_name);
        free(snes_buf);
        free(native_buf);
        return false;
    }
    if (native_size &&
        !recomp_native_context_load(native_buf, native_size)) {
        SR_LOG_ERROR("%s: native context restore failed", rec_name);
        free(snes_buf);
        free(native_buf);
        return false;
    }
    free(snes_buf);
    free(native_buf);
    snesrecomp_reset_wide_transition_state();
    platform_reset_speed();
    SR_LOG_INFO("%s loaded: %s%s", rec_name, loaded_path,
                used_backup ? " (backup)" : "");
    printf("smk: loaded %s <- %s%s\n", rec_name, loaded_path,
           used_backup ? " (backup)" : "");
    fflush(stdout);
    return true;
}

int snesrecomp_quick_save(void) {
    int slot = snesrecomp_savestate_quick_next_slot();
    if (slot < SNESRECOMP_QUICKSAVE_SLOT_BASE ||
        slot >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
        return -1;
    if (!snesrecomp_save_slot(slot)) return -1;
    return slot - SNESRECOMP_QUICKSAVE_SLOT_BASE + 1;
}

int snesrecomp_quick_load(void) {
    int quick_index = snesrecomp_savestate_quick_latest();
    if (quick_index < 0 || quick_index >= SNESRECOMP_QUICKSAVE_SLOTS)
        return -1;
    int slot = SNESRECOMP_QUICKSAVE_SLOT_BASE + quick_index;
    if (!snesrecomp_load_slot(slot)) return -1;
    return quick_index + 1;
}

/* FNV-1a hash of WRAM — for netplay desync detection / lockstep verification. */
uint32_t snesrecomp_wram_checksum(void) {
    if (!g_snesrecomp_snes) return 0;
    uint32_t h = 2166136261u;
    for (int i = 0; i < 0x20000; i++) { h ^= g_snesrecomp_snes->ram[i]; h *= 16777619u; }
    return h;
}

void snesrecomp_active_video_rect(int *x, int *y, int *w, int *h) {
    /* ppu_putPixels places active content (224 lines, doubled) at rows
     * 16..463, leaving 16px black at top and 14px at bottom. In Wide View the
     * active width is 704 (352 logical at 2x); otherwise it stays 512. */
    *x = 0;
    *w = snesrecomp_framebuffer_width();
    if (g_snesrecomp_snes && g_snesrecomp_snes->ppu && g_snesrecomp_snes->ppu->frameOverscan) {
        *y = 4;  *h = 470;   /* overscan frame — show ~full height */
    } else {
        *y = 16; *h = 448;   /* 224 active NTSC lines, 2x */
    }
}

void snesrecomp_set_wide_view(bool enabled) {
    s_wide_view = enabled;
    if (g_snesrecomp_snes && g_snesrecomp_snes->ppu)
        ppu_setWideView(g_snesrecomp_snes->ppu, enabled);
}

bool snesrecomp_wide_view_enabled(void) {
    return s_wide_view;
}

void snesrecomp_set_sprite0_oam_x(uint8_t low, bool high) {
    if (!g_snesrecomp_snes || !g_snesrecomp_snes->ppu) return;
    g_snesrecomp_snes->ppu->oam[0] = (uint16_t)((g_snesrecomp_snes->ppu->oam[0] & 0xFF00u) | low);
    if (high)
        g_snesrecomp_snes->ppu->highOam[0] |= 0x01u;
    else
        g_snesrecomp_snes->ppu->highOam[0] &= (uint8_t)~0x01u;
}

bool snesrecomp_wide_transition_skip(void) {
    static bool toggle = false;
    if (!s_wide_view || !g_snesrecomp_snes || !g_snesrecomp_snes->ppu ||
        !ppu_wideViewEnabled(g_snesrecomp_snes->ppu))
        return false;
    /* Fully hidden/black frames can skip every wait; while fading, skip every
     * other wait so the screen still animates rather than cutting hard. This
     * only collapses wait loops; frame pacing remains 1:1 so the audio stream
     * stays continuous (the extra-frame cap is handled separately). */
    if (g_snesrecomp_snes->ppu->forcedBlank || g_snesrecomp_snes->ppu->brightness == 0)
        return true;
    if (g_snesrecomp_snes->ppu->brightness < 15) {
        toggle = !toggle;
        return toggle;
    }
    return false;
}

int snesrecomp_framebuffer_width(void) {
    return (s_wide_view && g_snesrecomp_snes && g_snesrecomp_snes->ppu && ppu_wideViewEnabled(g_snesrecomp_snes->ppu))
               ? 704 : 512;
}

int snesrecomp_framebuffer_height(void) {
    return 478;
}

void snesrecomp_trigger_vblank(void) {
    if (!g_snesrecomp_snes) return;
    g_snesrecomp_snes->inVblank = true;
    g_snesrecomp_snes->inNmi = true;
}

const uint8_t *snesrecomp_get_framebuffer(void) {
    return s_pixel_buf;
}

const int16_t *snesrecomp_get_audio_samples(int *sample_count) {
    if (sample_count) *sample_count = SAMPLES_PER_FRAME * 2;
    return s_audio_buf;
}

void snesrecomp_dump_ppu(const char *filepath) {
    FILE *dbg = fopen(filepath, "w");
    if (!dbg) return;
    fprintf(dbg, "g_snesrecomp_snes=%p\n", (void*)g_snesrecomp_snes);
    if (!g_snesrecomp_snes) { fclose(dbg); return; }
    Ppu *ppu = g_snesrecomp_snes->ppu;
    fprintf(dbg, "ppu=%p\n", (void*)ppu);
    if (!ppu) { fclose(dbg); return; }
    fprintf(dbg, "forcedBlank=%d brightness=%d mode=%d evenFrame=%d\n",
           ppu->forcedBlank, ppu->brightness, ppu->mode, ppu->evenFrame);
    fprintf(dbg, "M7 matrix a=%d b=%d c=%d d=%d x=%d y=%d h=%d v=%d  startX=%d startY=%d sel=%d extBg=%d\n",
           ppu->m7matrix[0], ppu->m7matrix[1], ppu->m7matrix[2], ppu->m7matrix[3],
           ppu->m7matrix[4], ppu->m7matrix[5], ppu->m7matrix[6], ppu->m7matrix[7],
           ppu->m7startX, ppu->m7startY, ppu->m7largeField, ppu->m7extBg);
    fprintf(dbg, "layer mainScreenEnabled: %d %d %d %d %d\n",
           ppu->layer[0].mainScreenEnabled, ppu->layer[1].mainScreenEnabled,
           ppu->layer[2].mainScreenEnabled, ppu->layer[3].mainScreenEnabled,
           ppu->layer[4].mainScreenEnabled);
    fprintf(dbg, "BG tilemapAdr: %04X %04X %04X %04X\n",
           ppu->bgLayer[0].tilemapAdr, ppu->bgLayer[1].tilemapAdr,
           ppu->bgLayer[2].tilemapAdr, ppu->bgLayer[3].tilemapAdr);
    fprintf(dbg, "BG tileAdr: %04X %04X %04X %04X\n",
           ppu->bgLayer[0].tileAdr, ppu->bgLayer[1].tileAdr,
           ppu->bgLayer[2].tileAdr, ppu->bgLayer[3].tileAdr);
    /* Per-BG geometry + screen enables. Enough to explain "right tiles, wrong
     * place / wrong colours" without opening a debugger. */
    fprintf(dbg, "bg3priority=%d\n", ppu->bg3priority);
    for (int b = 0; b < 4; b++) {
        fprintf(dbg, "BG%d: tilemapAdr=$%04X tileAdr=$%04X hScroll=%d vScroll=%d "
                     "wider=%d higher=%d bigTiles=%d mosaic=%d "
                     "main=%d sub=%d mainWin=%d subWin=%d\n",
                b + 1,
                ppu->bgLayer[b].tilemapAdr, ppu->bgLayer[b].tileAdr,
                ppu->bgLayer[b].hScroll, ppu->bgLayer[b].vScroll,
                ppu->bgLayer[b].tilemapWider, ppu->bgLayer[b].tilemapHigher,
                ppu->bgLayer[b].bigTiles, ppu->bgLayer[b].mosaicEnabled,
                ppu->layer[b].mainScreenEnabled, ppu->layer[b].subScreenEnabled,
                ppu->layer[b].mainScreenWindowed, ppu->layer[b].subScreenWindowed);
    }
    /* First two BG3 tilemap rows — the toolbar strip lives here. */
    for (int row = 0; row < 3; row++) {
        fprintf(dbg, "BG3 map row %d ($%04X): ", row,
                (unsigned)(ppu->bgLayer[2].tilemapAdr + row * 32));
        for (int col = 0; col < 16; col++)
            fprintf(dbg, "%04X ",
                    ppu->vram[(ppu->bgLayer[2].tilemapAdr + row * 32 + col) & 0x7FFF]);
        fprintf(dbg, "\n");
    }
    fprintf(dbg, "CGRAM[0-7]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->cgram[0], ppu->cgram[1], ppu->cgram[2], ppu->cgram[3],
           ppu->cgram[4], ppu->cgram[5], ppu->cgram[6], ppu->cgram[7]);
    fprintf(dbg, "VRAM[0-7]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0], ppu->vram[1], ppu->vram[2], ppu->vram[3],
           ppu->vram[4], ppu->vram[5], ppu->vram[6], ppu->vram[7]);
    /* Dump VRAM at key tilemap addresses */
    fprintf(dbg, "VRAM[$1000-$1007]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0x1000], ppu->vram[0x1001], ppu->vram[0x1002], ppu->vram[0x1003],
           ppu->vram[0x1004], ppu->vram[0x1005], ppu->vram[0x1006], ppu->vram[0x1007]);
    fprintf(dbg, "VRAM[$1400-$1407]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0x1400], ppu->vram[0x1401], ppu->vram[0x1402], ppu->vram[0x1403],
           ppu->vram[0x1400+4], ppu->vram[0x1400+5], ppu->vram[0x1400+6], ppu->vram[0x1400+7]);
    fprintf(dbg, "VRAM[$C000-$C007]: %04X %04X %04X %04X %04X %04X %04X %04X\n",
           ppu->vram[0xC000&0x7FFF], ppu->vram[(0xC001)&0x7FFF], ppu->vram[(0xC002)&0x7FFF], ppu->vram[(0xC003)&0x7FFF],
           ppu->vram[(0xC004)&0x7FFF], ppu->vram[(0xC005)&0x7FFF], ppu->vram[(0xC006)&0x7FFF], ppu->vram[(0xC007)&0x7FFF]);
    /* VRAM size check */
    int vram_nonzero = 0;
    for (int i = 0; i < 0x8000; i++) {
        if (ppu->vram[i] != 0) vram_nonzero++;
    }
    fprintf(dbg, "VRAM total nonzero words: %d / 32768\n", vram_nonzero);
    /* VRAM heatmap: count nonzero words in each 1K-word block */
    fprintf(dbg, "VRAM heatmap (1K-word blocks, word addr):\n");
    for (int blk = 0; blk < 32; blk++) {
        int cnt = 0;
        for (int j = 0; j < 0x400; j++) {
            if (ppu->vram[blk * 0x400 + j] != 0) cnt++;
        }
        if (cnt > 0) {
            fprintf(dbg, "  $%04X-$%04X: %4d / 1024 nonzero\n",
                   blk * 0x400, blk * 0x400 + 0x3FF, cnt);
        }
    }
    /* OBJ settings */
    fprintf(dbg, "objSize=%d objTileAdr1=$%04X objTileAdr2=$%04X\n",
           ppu->objSize, ppu->objTileAdr1, ppu->objTileAdr2);
    /* OAM entries (first 16 sprites) */
    fprintf(dbg, "OAM (first 16 sprites):\n");
    for (int i = 0; i < 16; i++) {
        int idx = i * 2;
        uint16_t w0 = ppu->oam[idx];
        uint16_t w1 = ppu->oam[idx + 1];
        uint8_t x = w0 & 0xFF;
        uint8_t y = w0 >> 8;
        uint8_t tile = w1 & 0xFF;
        int nt = (w1 >> 8) & 1;
        int pal = (w1 >> 9) & 7;
        int pri = (w1 >> 12) & 3;
        int hf = (w1 >> 14) & 1;
        int vf = (w1 >> 15) & 1;
        /* High OAM: size + X bit 9 */
        int hi_byte = ppu->highOam[idx >> 3];
        int x9 = (hi_byte >> (idx & 7)) & 1;
        int sz = (hi_byte >> ((idx & 7) + 1)) & 1;
        fprintf(dbg, "  [%2d] x=%3d%s y=%3d tile=$%02X nt=%d pal=%d pri=%d hf=%d vf=%d sz=%d\n",
               i, x | (x9 << 8), x9 ? "+" : " ", y, tile, nt, pal, pri, hf, vf, sz);
    }
    /* CGRAM OBJ palette (entries 128-143 = OBJ palette 0) */
    for (int p = 0; p < 8; p++) {
        fprintf(dbg, "CGRAM OBJ pal %d (%d-%d): ", p, 128+p*16, 128+p*16+15);
        for (int i = 128+p*16; i < 128+p*16+16; i++) {
            fprintf(dbg, "%04X ", ppu->cgram[i]);
        }
        fprintf(dbg, "\n");
    }
    /* VRAM at sprite tile base ($4000) - first 16 words */
    fprintf(dbg, "VRAM[$4000-$400F]: ");
    for (int i = 0; i < 16; i++) {
        fprintf(dbg, "%04X ", ppu->vram[0x4000 + i]);
    }
    fprintf(dbg, "\n");
    /* VRAM at DMA'd sprite tile locations (per slot) */
    {
        static const uint16_t slot_vram[] = {0x5800,0x5840,0x5880,0x58C0,0x5C00,0x5C40,0x5C80,0x5CC0};
        for (int s = 0; s < 8; s++) {
            uint16_t base = slot_vram[s];
            int nz = 0;
            for (int w = 0; w < 16; w++) {
                if (ppu->vram[base + w] != 0) nz++;
            }
            fprintf(dbg, "VRAM[$%04X] slot%d: %d/16 nonzero", base, s, nz);
            if (nz > 0) {
                fprintf(dbg, " first4: %04X %04X %04X %04X",
                       ppu->vram[base], ppu->vram[base+1], ppu->vram[base+2], ppu->vram[base+3]);
            }
            fprintf(dbg, "\n");
        }
    }
    /* WRAM OAM staging buffer at $0200 (first 16 bytes) */
    fprintf(dbg, "WRAM[$0200-$020F]: ");
    for (int i = 0; i < 16; i++) {
        fprintf(dbg, "%02X ", g_snesrecomp_snes->ram[0x0200 + i]);
    }
    fprintf(dbg, "\n");
    /* WRAM OAM "PUSH START" region at $03D0 (48 bytes = 12 sprites) */
    fprintf(dbg, "WRAM[$03D0-$03FF]: ");
    for (int i = 0; i < 48; i++) {
        fprintf(dbg, "%02X ", g_snesrecomp_snes->ram[0x03D0 + i]);
    }
    fprintf(dbg, "\n");
    /* WRAM OAM high table at $0400 (32 bytes) */
    fprintf(dbg, "WRAM[$0400-$041F]: ");
    for (int i = 0; i < 32; i++) {
        fprintf(dbg, "%02X ", g_snesrecomp_snes->ram[0x0400 + i]);
    }
    fprintf(dbg, "\n");
    /* PPU OAM entries 116-127 */
    fprintf(dbg, "OAM (sprites 116-127):\n");
    for (int i = 116; i < 128; i++) {
        int idx = i * 2;
        uint16_t w0 = ppu->oam[idx];
        uint16_t w1 = ppu->oam[idx + 1];
        uint8_t x = w0 & 0xFF;
        uint8_t y = w0 >> 8;
        uint8_t tile = w1 & 0xFF;
        int nt = (w1 >> 8) & 1;
        int pal = (w1 >> 9) & 7;
        int pri = (w1 >> 12) & 3;
        int hf = (w1 >> 14) & 1;
        int vf = (w1 >> 15) & 1;
        int hi_byte = ppu->highOam[idx >> 3];
        int x9 = (hi_byte >> (idx & 7)) & 1;
        int sz = (hi_byte >> ((idx & 7) + 1)) & 1;
        fprintf(dbg, "  [%3d] x=%3d%s y=%3d tile=$%02X nt=%d pal=%d pri=%d hf=%d vf=%d sz=%d\n",
               i, x | (x9 << 8), x9 ? "+" : " ", y, tile, nt, pal, pri, hf, vf, sz);
    }
    /* pixelBuffer check */
    int pb_nonzero = 0;
    for (int i = 0; i < 512 * 2 * 239 * 4; i += 101) {
        if (ppu->pixelBuffer[i] != 0) pb_nonzero++;
    }
    fprintf(dbg, "pixelBuffer nonzero: %d\n", pb_nonzero);
    int sb_nonzero = 0;
    for (int i = 0; i < 512 * 478 * 4; i += 101) {
        if (s_pixel_buf[i] != 0) sb_nonzero++;
    }
    fprintf(dbg, "s_pixel_buf nonzero: %d\n", sb_nonzero);
    fclose(dbg);

    /* Save BMP screenshot alongside the PPU dump */
    {
        /* Build BMP path from filepath: replace extension with .bmp */
        char bmp_path[512];
        strncpy(bmp_path, filepath, sizeof(bmp_path) - 1);
        bmp_path[sizeof(bmp_path) - 1] = '\0';
        char *dot = strrchr(bmp_path, '.');
        if (dot) strcpy(dot, ".bmp");
        else strcat(bmp_path, ".bmp");

        /* SNES renders 256x224 (or 512x224 in hi-res, but PPU buffer is 512 wide).
         * s_pixel_buf is 512x478x4 (RGBX). We save the left 256 pixels of 224 lines. */
        int w = 256, h = 224;
        FILE *bmp = fopen(bmp_path, "wb");
        if (bmp) {
            /* BMP header (54 bytes) */
            int row_stride = w * 3;
            int pad = (4 - (row_stride % 4)) % 4;
            int data_size = (row_stride + pad) * h;
            int file_size = 54 + data_size;
            uint8_t hdr[54];
            memset(hdr, 0, 54);
            hdr[0] = 'B'; hdr[1] = 'M';
            hdr[2] = file_size & 0xFF; hdr[3] = (file_size >> 8) & 0xFF;
            hdr[4] = (file_size >> 16) & 0xFF; hdr[5] = (file_size >> 24) & 0xFF;
            hdr[10] = 54; /* pixel data offset */
            hdr[14] = 40; /* DIB header size */
            hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
            hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
            hdr[26] = 1; /* planes */
            hdr[28] = 24; /* bits per pixel */
            hdr[34] = data_size & 0xFF; hdr[35] = (data_size >> 8) & 0xFF;
            hdr[36] = (data_size >> 16) & 0xFF; hdr[37] = (data_size >> 24) & 0xFF;
            fwrite(hdr, 1, 54, bmp);

            /* BMP stores bottom-up, BGR. */
            uint8_t pad_bytes[3] = {0, 0, 0};
            for (int y = h - 1; y >= 0; y--) {
                for (int x = 0; x < w; x++) {
                    int idx = y * 2048 + x * 8;
                    uint8_t bgr[3];
                    bgr[0] = s_pixel_buf[idx + 1]; /* B */
                    bgr[1] = s_pixel_buf[idx + 2]; /* G */
                    bgr[2] = s_pixel_buf[idx + 3]; /* R */
                    fwrite(bgr, 1, 3, bmp);
                }
                if (pad > 0) fwrite(pad_bytes, 1, pad, bmp);
            }
            fclose(bmp);
        }
    }
}

void snesrecomp_shutdown(void) {
    mp_shutdown();
    platform_shutdown();

    if (g_snesrecomp_snes) {
        snes_free(g_snesrecomp_snes);
        g_snesrecomp_snes = NULL;
    }

    SR_LOG_INFO("snesrecomp: shutdown complete");
    printf("snesrecomp: shutdown complete\n");
    snesrecomp_log_shutdown();
}
