/*
 * savestate.c — save-slot paths, labels, and executable build identity.
 */
#if !defined(_WIN32)
#define _GNU_SOURCE
#endif

#include "snesrecomp/savestate.h"
#include "snesrecomp/platform.h"
#include "snesrecomp/log.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define MKDIR(path) _mkdir(path)
#define FSYNC_FILE(f) _commit(_fileno(f))
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#define MKDIR(path) mkdir(path, 0777)
#define FSYNC_FILE(f) fsync(fileno(f))
#endif

static char s_save_dir[512];
static bool s_save_dir_ready;
static bool s_auto_migrate;
static bool s_prepare_done;

static void slot_prefix_number(int slot, const char **prefix, int *number) {
    if (slot < 0) slot = 0;
    if (slot >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS)
        slot = SNESRECOMP_TOTAL_SAVESTATE_SLOTS - 1;
    if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE) {
        *prefix = "quick";
        *number = slot - SNESRECOMP_QUICKSAVE_SLOT_BASE + 1;
    } else {
        *prefix = "slot";
        *number = slot + 1;
    }
}

const char *snesrecomp_savestate_dir(void) {
    if (s_save_dir_ready) return s_save_dir;
    s_save_dir[0] = '\0';
    s_auto_migrate = false;
    if (platform_is_headless() || getenv("SNESRECOMP_PAD_SCRIPT") ||
        getenv("SMK_SCRIPT")) {
        /* Verification/scripted runs keep the portable local folder so frame
         * baselines and copied test slots are deterministic and isolated. */
        snprintf(s_save_dir, sizeof(s_save_dir), "%s",
                 SNESRECOMP_SAVESTATE_DIR);
    } else {
        /* Live play reads and writes saves beside the game executable.  One
         * time on first use, missing slots are copied in from the previous
         * per-user save location and legacy savestates/ folders so older
         * saves remain loadable after upgrading. */
        char game_dir[512];
        const char *root = platform_game_dir(game_dir, sizeof(game_dir));
        if (root && *root)
            snprintf(s_save_dir, sizeof(s_save_dir), "%s/%s", root,
                     SNESRECOMP_SAVESTATE_LOCAL_DIR);
        else
            snprintf(s_save_dir, sizeof(s_save_dir), "%s",
                     SNESRECOMP_SAVESTATE_LOCAL_DIR);
        s_auto_migrate = true;
    }
    size_t n = strlen(s_save_dir);
    while (n > 1 && (s_save_dir[n - 1] == '/' || s_save_dir[n - 1] == '\\'))
        s_save_dir[--n] = '\0';
    s_save_dir_ready = true;
    return s_save_dir;
}

static bool path_is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool mkdir_p(const char *path) {
    if (!path || !*path) return false;
    char tmp[512];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return false;
    char *p = tmp;
    if (p[0] && p[1] == ':') p += 2; /* Windows drive prefix. */
    while (*p && *p != '/' && *p != '\\') p++;
    for (; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char sep = *p;
            *p = '\0';
            if (tmp[0] && !path_is_dir(tmp)) {
                if (MKDIR(tmp) != 0 && errno != EEXIST) return false;
                if (!path_is_dir(tmp)) return false;
            }
            *p = sep;
        }
    }
    if (!path_is_dir(tmp)) {
        if (MKDIR(tmp) != 0 && errno != EEXIST) return false;
        if (!path_is_dir(tmp)) return false;
    }
    return true;
}

static bool copy_file_atomic(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    char tmp[600];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", dst);
    FILE *out = (n > 0 && (size_t)n < sizeof(tmp)) ? fopen(tmp, "wb") : NULL;
    if (!out) { fclose(in); return false; }
    bool ok = true;
    uint8_t buf[16384];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) { ok = false; break; }
    }
    if (ferror(in)) ok = false;
    if (ok && fflush(out) != 0) ok = false;
    if (ok && FSYNC_FILE(out) != 0) ok = false;
    if (fclose(out) != 0) ok = false;
    fclose(in);
    if (!ok) { remove(tmp); return false; }
#if defined(_WIN32)
    remove(dst);
#endif
    if (rename(tmp, dst) != 0) { remove(tmp); return false; }
    return true;
}

static void migrate_file_if_missing(const char *legacy, const char *dest) {
    struct stat st;
    if (stat(legacy, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return;
    if (stat(dest, &st) == 0 && st.st_size > 0) return;
    if (!copy_file_atomic(legacy, dest))
        SR_LOG_WARN("save migration failed: %s -> %s", legacy, dest);
}

static void legacy_user_save_dir(char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    out[0] = '\0';
#if defined(_WIN32)
    const char *base = getenv("APPDATA");
    if (base && *base)
        snprintf(out, out_size, "%s/ShadowrunNative/saves", base);
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (home && *home)
        snprintf(out, out_size,
                 "%s/Library/Application Support/ShadowrunNative/saves",
                 home);
#else
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    if (xdg && *xdg)
        snprintf(out, out_size, "%s/shadowrun-native/saves", xdg);
    else if (home && *home)
        snprintf(out, out_size, "%s/.local/share/shadowrun-native/saves",
                 home);
#endif
}

static void migrate_from_dir(const char *legacy_dir, const char *dir) {
    if (!legacy_dir || !*legacy_dir || !dir || !*dir) return;
    if (!strcmp(legacy_dir, dir) || !path_is_dir(legacy_dir)) return;
    static const char *const suffixes[3] = { ".state", ".png", "_thumb.bmp" };
    for (int slot = 0; slot < SNESRECOMP_TOTAL_SAVESTATE_SLOTS; slot++) {
        const char *prefix = NULL;
        int number = 0;
        slot_prefix_number(slot, &prefix, &number);
        for (int i = 0; i < 3; i++) {
            char legacy[768], dest[512];
            snprintf(legacy, sizeof(legacy), "%s/%s_%02d%s",
                     legacy_dir, prefix, number, suffixes[i]);
            snprintf(dest, sizeof(dest), "%s/%s_%02d%s", dir, prefix,
                     number, suffixes[i]);
            migrate_file_if_missing(legacy, dest);

            snprintf(legacy, sizeof(legacy), "%s/%s/%s_%02d%s.bak",
                     legacy_dir, SNESRECOMP_SAVESTATE_BACKUP_SUBDIR,
                     prefix, number, suffixes[i]);
            snprintf(dest, sizeof(dest), "%s/%s/%s_%02d%s.bak",
                     dir, SNESRECOMP_SAVESTATE_BACKUP_SUBDIR,
                     prefix, number, suffixes[i]);
            migrate_file_if_missing(legacy, dest);
        }
    }
    char legacy_idx[768], dest_idx[512];
    snprintf(legacy_idx, sizeof(legacy_idx), "%s/quicksave.idx",
             legacy_dir);
    snprintf(dest_idx, sizeof(dest_idx), "%s/quicksave.idx", dir);
    migrate_file_if_missing(legacy_idx, dest_idx);
}

static void migrate_legacy_saves(const char *dir) {
    if (!s_auto_migrate)
        return;
    /* Prefer previous live per-user saves when populating a fresh local
     * saves/ folder, then fill any remaining gaps from legacy savestates/
     * folders beside the game and in the launch directory. */
    char old_user[512];
    legacy_user_save_dir(old_user, sizeof(old_user));
    if (old_user[0])
        migrate_from_dir(old_user, dir);
    char game_dir[512];
    const char *root = platform_game_dir(game_dir, sizeof(game_dir));
    if (root && *root) {
        char legacy[768];
        int n = snprintf(legacy, sizeof(legacy), "%s/%s", root,
                         SNESRECOMP_SAVESTATE_DIR);
        if (n > 0 && (size_t)n < sizeof(legacy))
            migrate_from_dir(legacy, dir);
    }
    migrate_from_dir(SNESRECOMP_SAVESTATE_DIR, dir);
}

void snesrecomp_savestate_slot_paths(int slot,
                                     char *state_path, size_t state_size,
                                     char *image_path, size_t image_size,
                                     char *thumb_path, size_t thumb_size) {
    const char *dir = snesrecomp_savestate_dir();
    const char *prefix = "slot";
    int number = slot + 1;
    slot_prefix_number(slot, &prefix, &number);
    if (state_path && state_size)
        snprintf(state_path, state_size, "%s/%s_%02d.state",
                 dir, prefix, number);
    if (image_path && image_size)
        snprintf(image_path, image_size, "%s/%s_%02d.png",
                 dir, prefix, number);
    if (thumb_path && thumb_size)
        snprintf(thumb_path, thumb_size, "%s/%s_%02d_thumb.bmp",
                 dir, prefix, number);
}

void snesrecomp_savestate_backup_paths(int slot,
                                       char *state_path, size_t state_size,
                                       char *image_path, size_t image_size,
                                       char *thumb_path, size_t thumb_size) {
    const char *dir = snesrecomp_savestate_dir();
    const char *prefix = "slot";
    int number = slot + 1;
    slot_prefix_number(slot, &prefix, &number);
    if (state_path && state_size)
        snprintf(state_path, state_size,
                 "%s/%s/%s_%02d.state.bak",
                 dir, SNESRECOMP_SAVESTATE_BACKUP_SUBDIR, prefix, number);
    if (image_path && image_size)
        snprintf(image_path, image_size,
                 "%s/%s/%s_%02d.png.bak",
                 dir, SNESRECOMP_SAVESTATE_BACKUP_SUBDIR, prefix, number);
    if (thumb_path && thumb_size)
        snprintf(thumb_path, thumb_size,
                 "%s/%s/%s_%02d_thumb.bmp.bak",
                 dir, SNESRECOMP_SAVESTATE_BACKUP_SUBDIR, prefix, number);
}

bool snesrecomp_savestate_ensure_dir(void) {
    const char *dir = snesrecomp_savestate_dir();
    char backup[512];
    int n = snprintf(backup, sizeof(backup), "%s/%s", dir,
                     SNESRECOMP_SAVESTATE_BACKUP_SUBDIR);
    if (n <= 0 || (size_t)n >= sizeof(backup)) return false;
    if (!mkdir_p(dir) || !mkdir_p(backup)) return false;
    if (!s_prepare_done) {
        s_prepare_done = true;
        migrate_legacy_saves(dir);
    }
    return true;
}

bool snesrecomp_savestate_slot_exists(int slot) {
    if (slot < 0 || slot >= SNESRECOMP_TOTAL_SAVESTATE_SLOTS) return false;
    if (!snesrecomp_savestate_ensure_dir()) return false;
    char path[512];
    snesrecomp_savestate_slot_paths(slot, path, sizeof(path), NULL, 0, NULL, 0);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 0) return true;
    char backup[512];
    snesrecomp_savestate_backup_paths(slot, backup, sizeof(backup), NULL, 0,
                                       NULL, 0);
    return stat(backup, &st) == 0 && st.st_size > 0;
}

void snesrecomp_savestate_slot_label(int slot, char *out, size_t out_size) {
    if (!out || !out_size) return;
    if (!snesrecomp_savestate_slot_exists(slot)) {
        snprintf(out, out_size, "EMPTY");
        return;
    }
    char path[512];
    snesrecomp_savestate_slot_paths(slot, path, sizeof(path), NULL, 0, NULL, 0);
    struct stat st;
    if (stat(path, &st) != 0) {
        snesrecomp_savestate_backup_paths(slot, path, sizeof(path), NULL, 0,
                                          NULL, 0);
        if (stat(path, &st) != 0) {
            snprintf(out, out_size, "SAVED");
            return;
        }
    }
    struct tm tmv;
    time_t tt = st.st_mtime;
#if defined(_WIN32)
    localtime_s(&tmv, &tt);
#else
    localtime_r(&tt, &tmv);
#endif
    if (strftime(out, out_size, "%Y-%m-%d %H:%M", &tmv) == 0)
        snprintf(out, out_size, "SAVED");
}

void snesrecomp_savestate_slot_name(int slot, char *out, size_t out_size) {
    if (!out || !out_size) return;
    if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE &&
        slot < SNESRECOMP_TOTAL_SAVESTATE_SLOTS) {
        snprintf(out, out_size, "QUICK %02d",
                 slot - SNESRECOMP_QUICKSAVE_SLOT_BASE + 1);
    } else {
        if (slot < 0) slot = 0;
        if (slot >= SNESRECOMP_QUICKSAVE_SLOT_BASE)
            slot = SNESRECOMP_QUICKSAVE_SLOT_BASE - 1;
        snprintf(out, out_size, "SLOT %02d", slot + 1);
    }
}

/* The most recently written quick slot is persisted so F5's rotation keeps
 * cycling after a restart (and manual quick-slot saves update it too). */
static bool quicksave_index_path(char *out, size_t out_size) {
    int n = snprintf(out, out_size, "%s/quicksave.idx",
                     snesrecomp_savestate_dir());
    return n > 0 && (size_t)n < out_size;
}

int snesrecomp_savestate_quick_latest(void) {
    (void)snesrecomp_savestate_ensure_dir();
    char index_path[512];
    FILE *f = quicksave_index_path(index_path, sizeof(index_path))
                  ? fopen(index_path, "r") : NULL;
    if (f) {
        int idx = -1;
        int got = fscanf(f, "%d", &idx);
        fclose(f);
        if (got == 1 && idx >= 0 && idx < SNESRECOMP_QUICKSAVE_SLOTS &&
            snesrecomp_savestate_slot_exists(
                SNESRECOMP_QUICKSAVE_SLOT_BASE + idx)) {
            return idx;
        }
    }
    /* Fallback for a missing/stale index file: newest quick-save state by
     * modification time. */
    int best = -1;
    time_t best_mtime = 0;
    bool have = false;
    for (int q = 0; q < SNESRECOMP_QUICKSAVE_SLOTS; q++) {
        int slot = SNESRECOMP_QUICKSAVE_SLOT_BASE + q;
        if (!snesrecomp_savestate_slot_exists(slot)) continue;
        char path[512];
        snesrecomp_savestate_slot_paths(slot, path, sizeof(path),
                                        NULL, 0, NULL, 0);
        struct stat st;
        if (stat(path, &st) != 0) {
            snesrecomp_savestate_backup_paths(slot, path, sizeof(path),
                                              NULL, 0, NULL, 0);
            if (stat(path, &st) != 0) continue;
        }
        if (!have || st.st_mtime >= best_mtime) {
            best = q;
            best_mtime = st.st_mtime;
            have = true;
        }
    }
    return best;
}

int snesrecomp_savestate_quick_next_slot(void) {
    /* Fill any empty quick slot first; once all three exist, overwrite the
     * slot after the latest one (the oldest in the 1-2-3 cycle). */
    for (int q = 0; q < SNESRECOMP_QUICKSAVE_SLOTS; q++) {
        int slot = SNESRECOMP_QUICKSAVE_SLOT_BASE + q;
        if (!snesrecomp_savestate_slot_exists(slot)) return slot;
    }
    int latest = snesrecomp_savestate_quick_latest();
    if (latest < 0) latest = SNESRECOMP_QUICKSAVE_SLOTS - 1;
    return SNESRECOMP_QUICKSAVE_SLOT_BASE +
           ((latest + 1) % SNESRECOMP_QUICKSAVE_SLOTS);
}

void snesrecomp_savestate_quick_mark_latest(int quick_index) {
    if (quick_index < 0 || quick_index >= SNESRECOMP_QUICKSAVE_SLOTS) return;
    if (!snesrecomp_savestate_ensure_dir()) return;
    char index_path[512], tmp[600];
    if (!quicksave_index_path(index_path, sizeof(index_path))) return;
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp", index_path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    bool ok = fprintf(f, "%d\n", quick_index) > 0 && fflush(f) == 0;
    if (ok && FSYNC_FILE(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (!ok) { remove(tmp); return; }
#if defined(_WIN32)
    remove(index_path);
#endif
    if (rename(tmp, index_path) != 0) remove(tmp);
}

/* Identify the executable build so a native-context snapshot (which contains
 * fixed code return addresses) is only restored into the exact same binary. */
uint64_t snesrecomp_savestate_build_id(void) {
    static uint64_t cached = 0;
    if (cached) return cached;
    uint64_t h = 14695981039346656037ULL;
    FILE *f = NULL;
#if !defined(_WIN32)
    f = fopen("/proc/self/exe", "rb");
#endif
    if (f) {
        uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            for (size_t i = 0; i < n; i++) {
                h ^= buf[i];
                h *= 1099511628211ULL;
            }
        }
        fclose(f);
    } else {
        /* Fallback: hash fixed constants and ABI sizes; still deterministic. */
        const uint64_t parts[] = {
            0x534852554EULL, (uint64_t)sizeof(void *),
            (uint64_t)sizeof(uint64_t), 0x1993ULL
        };
        for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++)
            h = (h ^ parts[i]) * 1099511628211ULL;
    }
    cached = h ? h : 1;
    return cached;
}
