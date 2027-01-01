/*
 * srrun.c — harness for the snesrecomp-based Shadowrun port.
 *
 * Runtime:
 *   --native           strict native build (CPU-free frame driver); required.
 *                      The emulated/hybrid runtime paths were removed.
 *
 * Generated C (from tools/autogen.py) exposes optional weak symbols:
 *   gen_register_all(), gen_register_usable()
 */
#include <snesrecomp/snesrecomp.h>
#include "snes.h"
#include "apu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#define SRRUN_MKDIR(path) _mkdir(path)
#else
#define SRRUN_MKDIR(path) mkdir(path, 0777)
#endif

extern Snes *snesrecomp_get_snes(void);

static int frame_in_spec(const char *spec, int f) {
    if (!spec || !*spec) return 1;
    const char *p = spec;
    while (*p) {
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (v == f) return 1;
        if (!end || end == p) break;
        p = (*end == ',') ? end + 1 : end;
    }
    return 0;
}

#if defined(__APPLE__)
/* Darwin linkers require optional registration symbols to resolve.  The native
 * lift always provides gen_register_all; gen_register_usable is not emitted. */
extern void gen_register_all(void);
#else
extern void gen_register_all(void) __attribute__((weak));
extern void gen_register_usable(void) __attribute__((weak));
#endif

static uint64_t fnv1a64(const void *data, size_t len, uint64_t h) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) { h ^= p[i]; h *= 0x100000001b3ULL; }
    return h;
}

int main(int argc, char **argv) {
    argc = snesrecomp_parse_args(argc, argv); /* strips --headless/--record */

    const char *rom = NULL;
    const char *csv_path = NULL;
    const char *audio_dir = NULL;
    int frames = 600;
    bool native = false;
    bool no_launcher = false;
    int load_slot = 0;
    int save_slot = 0;
    int save_frame = 1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--rom") && i + 1 < argc) rom = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--csv") && i + 1 < argc) csv_path = argv[++i];
        else if (!strcmp(argv[i], "--audio-dir") && i + 1 < argc) audio_dir = argv[++i];
        else if (!strcmp(argv[i], "--native")) native = true;
        else if (!strcmp(argv[i], "--no-launcher")) no_launcher = true;
        else if (!strcmp(argv[i], "--load-slot") && i + 1 < argc)
            load_slot = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--save-slot") && i + 1 < argc)
            save_slot = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--save-frame") && i + 1 < argc)
            save_frame = atoi(argv[++i]);
        else if (argv[i][0] != '-') rom = argv[i];
    }
    /* A ROM argument is optional once extracted_data/ has been populated, and
     * the interactive startup launcher can run without any data so the user
     * can pick a ROM and extract it on a fresh setup. */
    bool launcher_possible = !no_launcher && !getenv("SMK_NO_LAUNCHER") &&
                             !getenv("SMK_SCRIPT") && !platform_is_headless();
    if (!rom && !snesrecomp_extracted_data_available() && !launcher_possible) {
        SR_LOG_ERROR("srrun: no ROM or extracted data available");
        fprintf(stderr, "usage: srrun [--rom ROM] [--frames N|0=until closed] "
                        "[--native] [--load-slot 1..10] "
                        "[--save-slot 1..10 --save-frame F]\n");
        return 1;
    }
    /* Native-only runtime: the emulator/interpreter paths no longer exist. */
    if (!native) {
        SR_LOG_ERROR("srrun: strict --native is required (emulated runtime was removed)");
        fprintf(stderr, "srrun: pass --native; only the strict native runtime is supported\n");
        return 1;
    }

    SR_LOG_INFO("srrun: start rom='%s' frames=%d native=%d no_launcher=%d",
                rom ? rom : "(extracted_data)", frames, native ? 1 : 0,
                no_launcher ? 1 : 0);
    if (!snesrecomp_init("Shadowrun C port", 6)) return 1;
    bool loaded = snesrecomp_load_rom(rom);
    if (!loaded && !launcher_possible) {
        SR_LOG_ERROR("srrun: could not load ROM or extracted data");
        snesrecomp_shutdown();
        return 1;
    }

    {
        extern void sr_native_boot(void) __attribute__((weak));
        extern void sr_native_nmi(void) __attribute__((weak));
        extern void sr_native_register(void) __attribute__((weak));
        if (!sr_native_boot || !sr_native_nmi) {
            SR_LOG_ERROR("srrun: --native requires linked native glue");
            return 1;
        }
#if defined(__APPLE__)
        gen_register_all();
#else
        const char *nreg = getenv("SR_NATIVE_REG");
        if (nreg && !strcmp(nreg, "usable") && gen_register_usable) {
            gen_register_usable();
        } else if (gen_register_all) {
            gen_register_all();
        } else if (gen_register_usable) {
            gen_register_usable();
        }
#endif
        if (sr_native_register) sr_native_register();
        recomp_native_set_entries(sr_native_boot, sr_native_nmi);
    }

    if (load_slot > 0) {
        if (load_slot > SNESRECOMP_SAVESTATE_SLOTS) {
            SR_LOG_ERROR("srrun: --load-slot must be 1..%d",
                         SNESRECOMP_SAVESTATE_SLOTS);
            snesrecomp_shutdown();
            return 1;
        }
        if (!snesrecomp_rom_loaded()) {
            SR_LOG_ERROR("srrun: --load-slot requires ROM or extracted data");
            snesrecomp_shutdown();
            return 1;
        }
        SR_LOG_INFO("srrun: loading save slot %d", load_slot);
        if (!snesrecomp_load_slot(load_slot - 1)) {
            SR_LOG_ERROR("srrun: save slot %d could not be loaded", load_slot);
            snesrecomp_shutdown();
            return 1;
        }
        no_launcher = true;
    }

    if (!no_launcher && !getenv("SMK_NO_LAUNCHER") && !getenv("SMK_SCRIPT") &&
        !platform_is_headless()) {
        if (!snesrecomp_show_launcher()) {
            snesrecomp_shutdown();
            return 0;
        }
        /* On a fresh setup the launcher may have just extracted the chosen ROM
         * data; load it only after Start is selected, so browsing/extracting
         * without starting never leaves a half-initialized runtime. */
        if (!snesrecomp_rom_loaded() && !snesrecomp_load_rom(rom)) {
            SR_LOG_ERROR("srrun: no ROM data loaded after launcher");
            snesrecomp_shutdown();
            return 1;
        }
    } else {
        if (!snesrecomp_rom_loaded()) {
            SR_LOG_ERROR("srrun: could not load ROM or extracted data");
            snesrecomp_shutdown();
            return 1;
        }
        platform_apply_game_display_mode();
    }

    for (int f = 0; frames <= 0 || f < frames; f++) {
        if (save_slot > 0 && f == save_frame) {
            if (save_slot > SNESRECOMP_SAVESTATE_SLOTS) {
                SR_LOG_ERROR("srrun: --save-slot must be 1..%d",
                             SNESRECOMP_SAVESTATE_SLOTS);
                break;
            }
            if (!snesrecomp_save_slot(save_slot - 1)) {
                SR_LOG_ERROR("srrun: save slot %d failed at frame %d",
                             save_slot, f);
                break;
            }
            save_slot = 0;
        }
        if (!snesrecomp_realframe_begin()) break;
        snesrecomp_realframe_end();
        if (audio_dir && frame_in_spec(getenv("SNESRECOMP_AUDIO_FRAMES"), f)) {
            int count = 0;
            const int16_t *samples = snesrecomp_get_audio_samples(&count);
            char dir[1024], path[1100];
            snprintf(dir, sizeof(dir), "%s/frame_%05d", audio_dir, f);
            SRRUN_MKDIR(dir);
            snprintf(path, sizeof(path), "%s/audio.s16", dir);
            FILE *af = fopen(path, "wb");
            if (af) {
                if (samples && count > 0)
                    fwrite(samples, sizeof(int16_t), (size_t)count, af);
                fclose(af);
            }
            if (getenv("SNESRECOMP_DUMP_APU")) {
                Snes *sn = snesrecomp_get_snes();
                if (sn && sn->apu) {
                    snprintf(path, sizeof(path), "%s/aram.bin", dir);
                    FILE *df = fopen(path, "wb");
                    if (df) { fwrite(sn->apu->ram, 1, 0x10000, df); fclose(df); }
                }
                int sz = snes_saveState(sn, NULL);
                if (sz > 0) {
                    uint8_t *st = malloc((size_t)sz);
                    if (st) {
                        snes_saveState(sn, st);
                        snprintf(path, sizeof(path), "%s/state.bin", dir);
                        FILE *df = fopen(path, "wb");
                        if (df) { fwrite(st, 1, (size_t)sz, df); fclose(df); }
                        free(st);
                    }
                }
            }
        }
        if (csv_path) {
            const uint8_t *fb = snesrecomp_get_framebuffer();
            int fbw = snesrecomp_framebuffer_width();
            int fbh = snesrecomp_framebuffer_height();
            uint64_t fbh_ = fnv1a64(fb, (size_t)fbw * (size_t)fbh * 4u,
                                    0xcbf29ce484222325ULL);
            FILE *csv = (f == 0) ? fopen(csv_path, "w") : fopen(csv_path, "a");
            if (csv) {
                const char *cyc_env = getenv("SNESRECOMP_CSV_CYCLES");
                Snes *sn = snesrecomp_get_snes();
                if (f == 0) fprintf(csv, "frame,wram,fb%s\n", cyc_env ? ",cycles,vpos,frames,inblank" : "");
                fprintf(csv, "%d,%08X,%016llX", f, snesrecomp_wram_checksum(),
                        (unsigned long long)fbh_);
                if (cyc_env)
                    fprintf(csv, ",%llu,%u,%u,%d", sn ? (unsigned long long)sn->cycles : 0ULL,
                            sn ? sn->vPos : 0, sn ? sn->frames : 0, sn ? (int)sn->inVblank : 0);
                fprintf(csv, "\n");
                fclose(csv);
            }
        }
    }

    printf("final wram checksum: %08X\n", snesrecomp_wram_checksum());
    SR_LOG_INFO("srrun: exit final wram checksum %08X", snesrecomp_wram_checksum());

    snesrecomp_shutdown();
    return 0;
}
