/*
 * version_update.c — launcher build version and GitHub release update check.
 *
 * The check runs once in a detached background thread so the launcher never
 * blocks on the network. The latest release is read from the project's GitHub
 * API (using curl, falling back to wget / PowerShell); when it is newer than
 * the build version, the launcher shows a clickable "Update Available" link
 * that opens the release page. When a successful check confirms the build is
 * current, the launcher shows "Up To Date" above the build version. Offline or
 * failed checks simply report no update and leave the build version visible.
 */
#include "snesrecomp/version_update.h"
#include "snesrecomp/platform.h"
#include "snesrecomp/log.h"

#include <SDL.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define SR_POPEN _popen
#define SR_PCLOSE _pclose
#define SR_PATH_SEP '\\'
#else
#include <dirent.h>
#include <unistd.h>
#define SR_POPEN popen
#define SR_PCLOSE pclose
#define SR_PATH_SEP '/'
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define SR_UPDATE_LATEST_API \
    "https://api.github.com/repos/" SHADOWRUN_GITHUB_REPO "/releases/latest"
#define SR_UPDATE_BODY_MAX 65536
#define SR_UPDATE_VERSION_LEN 48
#define SR_UPDATE_URL_LEN 512
#define SR_UPDATE_PATH_MAX 4096
#define SR_UPDATE_STATUS_LEN 192

#if defined(_WIN32)
#define SR_UPDATE_ASSET_NAME "shadowrun-native-windows-x86_64.zip"
#elif defined(__linux__) && (defined(__x86_64__) || defined(_M_X64))
#define SR_UPDATE_ASSET_NAME "shadowrun-native-linux-x86_64.tar.gz"
#elif defined(__APPLE__)
#define SR_UPDATE_ASSET_NAME "shadowrun-native-macos-universal.zip"
#else
#define SR_UPDATE_ASSET_NAME ""
#endif

/* Check state: 0 = not started, 1 = running, 2 = finished. */
static SDL_mutex *s_lock;
static int s_state;
static bool s_available;
static bool s_up_to_date;
static char s_latest[SR_UPDATE_VERSION_LEN];
static char s_url[SR_UPDATE_URL_LEN];
static char s_asset_url[SR_UPDATE_URL_LEN];

/* Self-update state, protected by s_lock. */
static int s_install_state;
static char s_install_status[SR_UPDATE_STATUS_LEN];
static char s_update_tmp[SR_UPDATE_PATH_MAX];
static char s_update_root[SR_UPDATE_PATH_MAX];
static char s_update_script[SR_UPDATE_PATH_MAX];
static char s_update_target[SR_UPDATE_PATH_MAX];
static char s_update_game[SR_UPDATE_PATH_MAX];
static char s_update_exe_name[128];
static bool s_update_package_mode;

const char *version_update_local_version(void) { return SHADOWRUN_VERSION; }

/* Read "major.minor.patch" numbers from a tag such as "v1.0.23". */
static void version_triplet(const char *text, int out[3]) {
    out[0] = out[1] = out[2] = 0;
    if (!text) return;
    const char *p = text;
    while (*p && !isdigit((unsigned char)*p)) p++;
    for (int i = 0; i < 3 && *p; i++) {
        char *end = NULL;
        out[i] = (int)strtol(p, &end, 10);
        if (!end || end == p) break;
        p = end;
        if (*p == '.') p++;
        else break;
    }
}

static bool version_is_newer(const char *local, const char *remote) {
    int a[3], b[3];
    version_triplet(local, a);
    version_triplet(remote, b);
    for (int i = 0; i < 3; i++) {
        if (b[i] != a[i]) return b[i] > a[i];
    }
    return false;
}

/* Run a shell command and capture its first out_size-1 stdout bytes. */
static bool capture_command(const char *cmd, char *out, size_t out_size) {
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    FILE *p = SR_POPEN(cmd, "r");
    if (!p) return false;
    size_t used = 0;
    char chunk[1024];
    for (;;) {
        size_t got = fread(chunk, 1, sizeof(chunk), p);
        if (got == 0) break;
        size_t room = out_size - 1 - used;
        size_t take = got < room ? got : room;
        if (take > 0) {
            memcpy(out + used, chunk, take);
            used += take;
        }
    }
    int status = SR_PCLOSE(p);
    out[used] = '\0';
    return status == 0 && used > 0;
}

static bool fetch_latest_release(char *body, size_t body_size) {
#ifdef _WIN32
    const char *first =
        "curl -fsSL --max-time 8 -A \"Shadowrun-SNES-Native-Port\" "
        "-H \"Accept: application/vnd.github+json\" "
        "\"" SR_UPDATE_LATEST_API "\" 2>NUL";
    const char *second =
        "powershell -NoProfile -Command \"try { (Invoke-WebRequest "
        "-UseBasicParsing -Uri '" SR_UPDATE_LATEST_API "' -Headers @{ "
        "'User-Agent' = 'Shadowrun-SNES-Native-Port' }).Content } "
        "catch { exit 1 }\"";
#else
    const char *first =
        "curl -fsSL --max-time 8 -A 'Shadowrun-SNES-Native-Port' "
        "-H 'Accept: application/vnd.github+json' "
        "'" SR_UPDATE_LATEST_API "' 2>/dev/null";
    const char *second =
        "wget -q -T 8 -O - '" SR_UPDATE_LATEST_API "' 2>/dev/null";
#endif
    if (capture_command(first, body, body_size) &&
        strstr(body, "\"tag_name\""))
        return true;
    if (capture_command(second, body, body_size) &&
        strstr(body, "\"tag_name\""))
        return true;
    return false;
}

/* Extract a JSON string value for a top-level key ("tag_name", "html_url"). */
static bool json_string_from(const char *start, const char *key,
                             char *out, size_t out_size) {
    if (!start || !key || !out || out_size == 0) return false;
    out[0] = '\0';
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(start, pattern);
    if (!p) return false;
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (n + 1 < out_size) out[n++] = *p;
        p++;
    }
    out[n] = '\0';
    return *p == '"' && n > 0;
}

static bool json_string(const char *body, const char *key,
                        char *out, size_t out_size) {
    return json_string_from(body, key, out, out_size);
}

/* Find the browser_download_url of a named asset in the release JSON. GitHub
 * emits each asset's "name" before its "browser_download_url"; stop at the
 * next asset's "name" so a missing asset cannot borrow a later URL. */
static bool find_asset_url(const char *body, const char *asset_name,
                           char *out, size_t out_size) {
    if (!body || !asset_name || !*asset_name || !out || out_size == 0)
        return false;
    out[0] = '\0';
    const char *p = body;
    while ((p = strstr(p, "\"name\"")) != NULL) {
        char name[160];
        if (json_string_from(p, "name", name, sizeof(name)) &&
            strcmp(name, asset_name) == 0) {
            const char *next = strstr(p + 6, "\"name\"");
            const char *url_key = strstr(p, "\"browser_download_url\"");
            if (url_key && (!next || url_key < next))
                return json_string_from(url_key, "browser_download_url",
                                        out, out_size);
        }
        p += 6;
    }
    return false;
}

static int SDLCALL update_check_thread(void *unused) {
    (void)unused;
    char *body = (char *)malloc(SR_UPDATE_BODY_MAX);
    char latest[SR_UPDATE_VERSION_LEN] = {0};
    char url[SR_UPDATE_URL_LEN] = {0};
    char asset[SR_UPDATE_URL_LEN] = {0};
    bool available = false;
    bool up_to_date = false;
    if (body && fetch_latest_release(body, SR_UPDATE_BODY_MAX)) {
        if (json_string(body, "tag_name", latest, sizeof(latest)) &&
            json_string(body, "html_url", url, sizeof(url))) {
            const char *local = version_update_local_version();
            if (strcasecmp(latest, local) != 0 &&
                version_is_newer(local, latest))
                available = true;
            else
                up_to_date = true;
            if (available)
                find_asset_url(body, SR_UPDATE_ASSET_NAME, asset,
                               sizeof(asset));
            SR_LOG_INFO("update: build=%s latest=%s %s (%s)%s%s", local,
                        latest, available ? "update available" : "up to date",
                        url, asset[0] ? " asset=" : "", asset);
        }
    }
    free(body);
    SDL_LockMutex(s_lock);
    if (available) {
        s_available = true;
        snprintf(s_latest, sizeof(s_latest), "%s", latest);
        snprintf(s_url, sizeof(s_url), "%s", url);
        snprintf(s_asset_url, sizeof(s_asset_url), "%s", asset);
    } else if (up_to_date) {
        s_up_to_date = true;
    }
    s_state = 2;
    SDL_UnlockMutex(s_lock);
    return 0;
}

void version_update_check_start(void) {
    if (!s_lock) s_lock = SDL_CreateMutex();
    if (!s_lock) return;
    SDL_LockMutex(s_lock);
    if (s_state != 0) {
        SDL_UnlockMutex(s_lock);
        return;
    }
    const char *off = getenv("SMK_NO_UPDATE_CHECK");
    if (off && *off && strcmp(off, "0") != 0) {
        s_state = 2;
        SDL_UnlockMutex(s_lock);
        return;
    }
    s_state = 1;
    SDL_UnlockMutex(s_lock);
    SDL_Thread *t = SDL_CreateThread(update_check_thread,
                                     "sr-update-check", NULL);
    if (!t) {
        SDL_LockMutex(s_lock);
        s_state = 2;
        SDL_UnlockMutex(s_lock);
        return;
    }
    SDL_DetachThread(t);
}

bool version_update_is_available(void) {
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool available = (s_state == 2) && s_available;
    SDL_UnlockMutex(s_lock);
    return available;
}

bool version_update_is_up_to_date(void) {
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool up_to_date = (s_state == 2) && s_up_to_date && !s_available;
    SDL_UnlockMutex(s_lock);
    return up_to_date;
}

bool version_update_get(char *latest_version, size_t latest_size,
                        char *release_url, size_t url_size) {
    if (latest_version && latest_size) latest_version[0] = '\0';
    if (release_url && url_size) release_url[0] = '\0';
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool available = (s_state == 2) && s_available;
    if (available) {
        if (latest_version && latest_size)
            snprintf(latest_version, latest_size, "%s", s_latest);
        if (release_url && url_size)
            snprintf(release_url, url_size, "%s", s_url);
    }
    SDL_UnlockMutex(s_lock);
    return available;
}

bool version_update_get_asset_url(char *asset_url, size_t url_size) {
    if (asset_url && url_size) asset_url[0] = '\0';
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool available = (s_state == 2) && s_available && s_asset_url[0];
    if (available && asset_url && url_size)
        snprintf(asset_url, url_size, "%s", s_asset_url);
    SDL_UnlockMutex(s_lock);
    return available;
}

/* ------------------------------------------------------------------------- */
/* Self-update: download the matching release asset, stage it, then hand off
 * to a detached helper that waits for this process to exit, replaces only
 * program files (never saves/config/extracted data), and restarts the game. */

static void install_set_status(const char *text) {
    if (!s_lock) return;
    SDL_LockMutex(s_lock);
    snprintf(s_install_status, sizeof(s_install_status), "%s",
             text ? text : "");
    SDL_UnlockMutex(s_lock);
}

static void install_fail(const char *text) {
    if (!s_lock) return;
    SDL_LockMutex(s_lock);
    snprintf(s_install_status, sizeof(s_install_status), "%s",
             text ? text : "UPDATE FAILED.");
    s_install_state = VERSION_UPDATE_INSTALL_FAILED;
    SDL_UnlockMutex(s_lock);
}

static void trim_trailing_seps(char *p) {
    size_t n = strlen(p);
    while (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\'))
        p[--n] = '\0';
}

static bool path_same(const char *a, const char *b) {
#ifdef _WIN32
    while (*a && *b) {
        char ca = (*a == '/') ? '\\' : *a;
        char cb = (*b == '/') ? '\\' : *b;
        if (tolower((unsigned char)ca) != tolower((unsigned char)cb))
            return false;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
#else
    return strcmp(a, b) == 0;
#endif
}

static void path_dirname(const char *path, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    snprintf(out, out_size, "%s", path ? path : "");
    char *slash = strrchr(out, '/');
#ifdef _WIN32
    char *bslash = strrchr(out, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    if (slash) *slash = '\0';
    trim_trailing_seps(out);
}

static const char *path_basename(const char *path) {
    if (!path) return "";
    const char *slash = strrchr(path, '/');
#ifdef _WIN32
    const char *bslash = strrchr(path, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
    return slash ? slash + 1 : path;
}

static bool make_dir(const char *path) {
    if (!path || !*path) return false;
#ifdef _WIN32
    if (_mkdir(path) == 0) return true;
#else
    if (mkdir(path, 0700) == 0) return true;
#endif
    return errno == EEXIST;
}

static bool make_temp_dir(char *out, size_t out_size) {
    if (!out || out_size == 0) return false;
#ifdef _WIN32
    const char *base = getenv("TEMP");
    if (!base || !*base) base = getenv("TMP");
    if (!base || !*base) base = ".";
    unsigned long pid = (unsigned long)GetCurrentProcessId();
#else
    const char *base = getenv("TMPDIR");
    if (!base || !*base) base = "/tmp";
    unsigned long pid = (unsigned long)getpid();
#endif
    for (int i = 0; i < 20; i++) {
        int n = snprintf(out, out_size, "%s%cshadowrun-update-%lu-%u-%d",
                         base, SR_PATH_SEP, pid, (unsigned)SDL_GetTicks(), i);
        if (n <= 0 || (size_t)n >= out_size) return false;
        if (make_dir(out)) return true;
    }
    return false;
}

static long file_size(const char *path) {
    if (!path || !*path) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return -1;
    }
    long sz = ftell(f);
    fclose(f);
    return sz;
}

#ifndef _WIN32
/* Single-quote a string for /bin/sh. */
static void shell_quote(const char *in, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    size_t o = 0;
    out[o++] = '\'';
    if (in) {
        for (const char *p = in; *p && o + 5 < out_size; p++) {
            if (*p == '\'') {
                memcpy(out + o, "'\\''", 4);
                o += 4;
            } else {
                out[o++] = *p;
            }
        }
    }
    out[o++] = '\'';
    out[o] = '\0';
}
#endif

#ifdef _WIN32
/* Single-quote a string for PowerShell. */
static void ps_quote(const char *in, char *out, size_t out_size) {
    if (!out || out_size == 0) return;
    size_t o = 0;
    out[o++] = '\'';
    if (in) {
        for (const char *p = in; *p && o + 3 < out_size; p++) {
            if (*p == '\'') {
                out[o++] = '\'';
                out[o++] = '\'';
            } else {
                out[o++] = *p;
            }
        }
    }
    out[o++] = '\'';
    out[o] = '\0';
}
#endif


static bool download_asset(const char *url, const char *dest) {
    if (!url || !*url || !dest || !*dest) return false;
#ifdef _WIN32
    char cmd[SR_UPDATE_PATH_MAX * 2 + 1024];
    snprintf(cmd, sizeof(cmd),
             "curl.exe -fsSL --retry 2 --connect-timeout 15 --max-time 300 "
             "-A \"Shadowrun-SNES-Native-Port\" -o \"%s\" \"%s\" >NUL 2>&1",
             dest, url);
    if (system(cmd) == 0 && file_size(dest) > 1024) return true;
    char qurl[1024], qdest[SR_UPDATE_PATH_MAX * 2];
    ps_quote(url, qurl, sizeof(qurl));
    ps_quote(dest, qdest, sizeof(qdest));
    snprintf(cmd, sizeof(cmd),
             "powershell -NoProfile -ExecutionPolicy Bypass -Command "
             "\"try { Invoke-WebRequest -UseBasicParsing -Uri %s -OutFile %s "
             "-ErrorAction Stop } catch { exit 1 }\"",
             qurl, qdest);
    return system(cmd) == 0 && file_size(dest) > 1024;
#else
    char qurl[1024], qdest[SR_UPDATE_PATH_MAX * 2];
    shell_quote(url, qurl, sizeof(qurl));
    shell_quote(dest, qdest, sizeof(qdest));
    char cmd[SR_UPDATE_PATH_MAX * 2 + 2048];
    snprintf(cmd, sizeof(cmd),
             "curl -fsSL --retry 2 --connect-timeout 15 --max-time 300 "
             "-A 'Shadowrun-SNES-Native-Port' -o %s %s >/dev/null 2>&1 || "
             "wget -q -T 30 -O %s %s >/dev/null 2>&1",
             qdest, qurl, qdest, qurl);
    return system(cmd) == 0 && file_size(dest) > 1024;
#endif
}

static bool extract_asset(const char *archive, const char *stage) {
#ifdef _WIN32
    char qarchive[SR_UPDATE_PATH_MAX * 2], qstage[SR_UPDATE_PATH_MAX * 2];
    ps_quote(archive, qarchive, sizeof(qarchive));
    ps_quote(stage, qstage, sizeof(qstage));
    char cmd[SR_UPDATE_PATH_MAX * 3 + 1024];
    snprintf(cmd, sizeof(cmd),
             "powershell -NoProfile -ExecutionPolicy Bypass -Command "
             "\"try { Expand-Archive -LiteralPath %s -DestinationPath %s "
             "-Force -ErrorAction Stop } catch { exit 1 }\"",
             qarchive, qstage);
    if (system(cmd) == 0) return true;
    snprintf(cmd, sizeof(cmd),
             "tar.exe -xf \"%s\" -C \"%s\" >NUL 2>&1", archive, stage);
    return system(cmd) == 0;
#elif defined(__APPLE__)
    char qarchive[SR_UPDATE_PATH_MAX * 2], qstage[SR_UPDATE_PATH_MAX * 2];
    shell_quote(archive, qarchive, sizeof(qarchive));
    shell_quote(stage, qstage, sizeof(qstage));
    char cmd[SR_UPDATE_PATH_MAX * 4 + 512];
    snprintf(cmd, sizeof(cmd),
             "unzip -q %s -d %s >/dev/null 2>&1 || "
             "ditto -x -k %s %s >/dev/null 2>&1",
             qarchive, qstage, qarchive, qstage);
    return system(cmd) == 0;
#else
    char qarchive[SR_UPDATE_PATH_MAX * 2], qstage[SR_UPDATE_PATH_MAX * 2];
    shell_quote(archive, qarchive, sizeof(qarchive));
    shell_quote(stage, qstage, sizeof(qstage));
    char cmd[SR_UPDATE_PATH_MAX * 3 + 512];
    snprintf(cmd, sizeof(cmd), "tar -xzf %s -C %s >/dev/null 2>&1",
             qarchive, qstage);
    return system(cmd) == 0;
#endif
}


static bool find_package_root(const char *stage, const char *exe_name,
                              char *out, size_t out_size) {
    if (!stage || !exe_name || !*exe_name || !out || out_size == 0)
        return false;
    char direct[SR_UPDATE_PATH_MAX];
    snprintf(direct, sizeof(direct), "%s%c%s", stage, SR_PATH_SEP, exe_name);
    struct stat st;
    if (stat(direct, &st) == 0 && S_ISREG(st.st_mode)) {
        snprintf(out, out_size, "%s", stage);
        return true;
    }
#ifdef _WIN32
    char pattern[SR_UPDATE_PATH_MAX];
    snprintf(pattern, sizeof(pattern), "%s\\*", stage);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        char candidate[SR_UPDATE_PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s\\%s\\%s", stage,
                 fd.cFileName, exe_name);
        DWORD attr = GetFileAttributesA(candidate);
        if (attr != INVALID_FILE_ATTRIBUTES &&
            !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            snprintf(out, out_size, "%s\\%s", stage, fd.cFileName);
            found = true;
            break;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return found;
#else
    DIR *d = opendir(stage);
    if (!d) return false;
    bool found = false;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        char dir[SR_UPDATE_PATH_MAX];
        snprintf(dir, sizeof(dir), "%s/%s", stage, ent->d_name);
        if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        char candidate[SR_UPDATE_PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, exe_name);
        if (stat(candidate, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(out, out_size, "%s", dir);
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
#endif
}

static void remove_temp_dir(const char *dir) {
    if (!dir || !*dir) return;
#ifdef _WIN32
    char cmd[SR_UPDATE_PATH_MAX * 2];
    snprintf(cmd, sizeof(cmd), "rmdir /S /Q \"%s\" >NUL 2>&1", dir);
    system(cmd);
#else
    char q[SR_UPDATE_PATH_MAX * 2];
    shell_quote(dir, q, sizeof(q));
    char cmd[SR_UPDATE_PATH_MAX * 2 + 32];
    snprintf(cmd, sizeof(cmd), "rm -rf %s >/dev/null 2>&1", q);
    system(cmd);
#endif
}

#ifndef _WIN32
static bool write_update_script_posix(const char *script_path, const char *tmp,
                                      const char *root, const char *target,
                                      const char *game, const char *exe_name,
                                      bool package_mode) {
    FILE *f = fopen(script_path, "w");
    if (!f) return false;
    char qtmp[SR_UPDATE_PATH_MAX * 2], qroot[SR_UPDATE_PATH_MAX * 2];
    char qtarget[SR_UPDATE_PATH_MAX * 2], qgame[SR_UPDATE_PATH_MAX * 2];
    char qexe[512];
    shell_quote(tmp, qtmp, sizeof(qtmp));
    shell_quote(root, qroot, sizeof(qroot));
    shell_quote(target, qtarget, sizeof(qtarget));
    shell_quote(game, qgame, sizeof(qgame));
    shell_quote(exe_name, qexe, sizeof(qexe));
    fprintf(f, "#!/bin/sh\n");
    fprintf(f, "PID=%ld\n", (long)getpid());
    fprintf(f, "TMP=%s\n", qtmp);
    fprintf(f, "SRC=%s\n", qroot);
    fprintf(f, "TARGET=%s\n", qtarget);
    fprintf(f, "GAME=%s\n", qgame);
    fprintf(f, "EXE=%s\n", qexe);
    fprintf(f, "MODE=%s\n", package_mode ? "'package'" : "'binary'");
    fprintf(f,
            "i=0\n"
            "while kill -0 \"$PID\" 2>/dev/null; do\n"
            "    i=$((i+1))\n"
            "    [ \"$i\" -ge 1200 ] && exit 1\n"
            "    sleep 0.1\n"
            "done\n"
            "rm -rf \"$SRC/saves\" \"$SRC/smk_config.ini\" "
            "\"$SRC/extracted_data\" \"$SRC/savestates\" "
            "\"$SRC/Shadowrun (USA).sfc\" 2>/dev/null\n"
            "if [ \"$MODE\" = \"package\" ]; then\n"
            "    cp -a \"$SRC\"/. \"$TARGET\"/ || exit 1\n"
            "else\n"
            "    cp -p \"$SRC/$EXE\" \"$TARGET/$EXE\" || exit 1\n"
            "    chmod 755 \"$TARGET/$EXE\" 2>/dev/null\n"
            "fi\n"
            "rm -rf \"$TMP\" 2>/dev/null\n"
            "cd \"$GAME\" 2>/dev/null || cd \"$TARGET\" 2>/dev/null || exit 1\n"
            "if [ \"$MODE\" = \"package\" ] && "
            "[ -x \"$TARGET/play_native.sh\" ]; then\n"
            "    exec \"$TARGET/play_native.sh\"\n"
            "fi\n"
            "exec \"$TARGET/$EXE\" --frames 0 --native\n");
    fclose(f);
    return true;
}
#endif


#ifdef _WIN32
static bool write_update_script_win(const char *script_path, const char *tmp,
                                    const char *root, const char *target,
                                    const char *game, const char *exe_name,
                                    bool package_mode) {
    FILE *f = fopen(script_path, "w");
    if (!f) return false;
    char qtmp[SR_UPDATE_PATH_MAX * 2], qroot[SR_UPDATE_PATH_MAX * 2];
    char qtarget[SR_UPDATE_PATH_MAX * 2], qgame[SR_UPDATE_PATH_MAX * 2];
    char qexe[512];
    ps_quote(tmp, qtmp, sizeof(qtmp));
    ps_quote(root, qroot, sizeof(qroot));
    ps_quote(target, qtarget, sizeof(qtarget));
    ps_quote(game, qgame, sizeof(qgame));
    ps_quote(exe_name, qexe, sizeof(qexe));
    fprintf(f, "$ErrorActionPreference = 'Stop'\n");
    fprintf(f, "$pidToWait = %lu\n", (unsigned long)GetCurrentProcessId());
    fprintf(f, "$tmp = %s\n", qtmp);
    fprintf(f, "$src = %s\n", qroot);
    fprintf(f, "$target = %s\n", qtarget);
    fprintf(f, "$game = %s\n", qgame);
    fprintf(f, "$exeName = %s\n", qexe);
    fprintf(f, "$mode = '%s'\n", package_mode ? "package" : "binary");
    fprintf(f,
            "$deadline = (Get-Date).AddSeconds(120)\n"
            "while (Get-Process -Id $pidToWait -ErrorAction SilentlyContinue) {\n"
            "    if ((Get-Date) -gt $deadline) { exit 1 }\n"
            "    Start-Sleep -Milliseconds 100\n"
            "}\n"
            "foreach ($p in @('saves','smk_config.ini','extracted_data',"
            "'savestates','Shadowrun (USA).sfc')) {\n"
            "    $rp = Join-Path $src $p\n"
            "    if (Test-Path -LiteralPath $rp) {\n"
            "        Remove-Item -LiteralPath $rp -Recurse -Force "
            "-ErrorAction SilentlyContinue\n"
            "    }\n"
            "}\n"
            "$ok = $false\n"
            "for ($try = 0; $try -lt 20 -and -not $ok; $try++) {\n"
            "    try {\n"
            "        if ($mode -eq 'package') {\n"
            "            Copy-Item -Path (Join-Path $src '*') "
            "-Destination $target -Recurse -Force -ErrorAction Stop\n"
            "        } else {\n"
            "            Copy-Item -LiteralPath (Join-Path $src $exeName) "
            "-Destination (Join-Path $target $exeName) -Force "
            "-ErrorAction Stop\n"
            "        }\n"
            "        $ok = $true\n"
            "    } catch {\n"
            "        Start-Sleep -Milliseconds 250\n"
            "    }\n"
            "}\n"
            "if (-not $ok) { exit 1 }\n"
            "Remove-Item -LiteralPath $tmp -Recurse -Force "
            "-ErrorAction SilentlyContinue\n"
            "Set-Location -LiteralPath $game\n"
            "$vbs = Join-Path $target 'launch-hidden.vbs'\n"
            "if ($mode -eq 'package' -and (Test-Path -LiteralPath $vbs)) {\n"
            "    Start-Process -FilePath 'wscript.exe' "
            "-ArgumentList ('\"' + $vbs + '\"') -WorkingDirectory $game\n"
            "} else {\n"
            "    Start-Process -FilePath (Join-Path $target $exeName) "
            "-ArgumentList @('--frames','0','--native') "
            "-WorkingDirectory $game\n"
            "}\n");
    fclose(f);
    return true;
}
#endif


static int SDLCALL update_install_thread(void *unused) {
    (void)unused;
    char url[SR_UPDATE_URL_LEN] = {0};
    char latest[SR_UPDATE_VERSION_LEN] = {0};
    SDL_LockMutex(s_lock);
    snprintf(url, sizeof(url), "%s", s_asset_url);
    snprintf(latest, sizeof(latest), "%s", s_latest);
    SDL_UnlockMutex(s_lock);
    if (!url[0]) {
        install_fail("NO UPDATE PACKAGE FOUND FOR THIS SYSTEM.");
        return 0;
    }

    char exe_path[SR_UPDATE_PATH_MAX], game_dir[SR_UPDATE_PATH_MAX];
    if (!platform_executable_path(exe_path, sizeof(exe_path))) {
        install_fail("COULD NOT LOCATE THE GAME EXECUTABLE.");
        return 0;
    }
    if (!platform_game_dir(game_dir, sizeof(game_dir))) {
        install_fail("COULD NOT LOCATE THE GAME FOLDER.");
        return 0;
    }
    char exe_dir[SR_UPDATE_PATH_MAX];
    path_dirname(exe_path, exe_dir, sizeof(exe_dir));
    const char *exe_name = path_basename(exe_path);
    if (!exe_name || !*exe_name) {
        install_fail("COULD NOT LOCATE THE GAME EXECUTABLE.");
        return 0;
    }
    trim_trailing_seps(exe_dir);
    trim_trailing_seps(game_dir);
    bool package_mode = path_same(exe_dir, game_dir);
    const char *target = package_mode ? game_dir : exe_dir;

    char tmp[SR_UPDATE_PATH_MAX];
    if (!make_temp_dir(tmp, sizeof(tmp))) {
        install_fail("COULD NOT CREATE A TEMP FOLDER.");
        return 0;
    }
    char archive[SR_UPDATE_PATH_MAX];
    snprintf(archive, sizeof(archive), "%s%c%s", tmp, SR_PATH_SEP,
             SR_UPDATE_ASSET_NAME);
    char stage[SR_UPDATE_PATH_MAX];
    snprintf(stage, sizeof(stage), "%s%cstage", tmp, SR_PATH_SEP);
    if (!make_dir(stage)) {
        remove_temp_dir(tmp);
        install_fail("COULD NOT CREATE A TEMP FOLDER.");
        return 0;
    }

    char status[SR_UPDATE_STATUS_LEN];
    if (latest[0])
        snprintf(status, sizeof(status), "DOWNLOADING %s...", latest);
    else
        snprintf(status, sizeof(status), "DOWNLOADING UPDATE...");
    install_set_status(status);

    if (!download_asset(url, archive)) {
        remove_temp_dir(tmp);
        install_fail("DOWNLOAD FAILED. CHECK YOUR CONNECTION.");
        return 0;
    }
    install_set_status("EXTRACTING UPDATE...");
    if (!extract_asset(archive, stage)) {
        remove_temp_dir(tmp);
        install_fail("COULD NOT EXTRACT THE UPDATE.");
        return 0;
    }
    char root[SR_UPDATE_PATH_MAX];
    if (!find_package_root(stage, exe_name, root, sizeof(root))) {
        remove_temp_dir(tmp);
        install_fail("UPDATE PACKAGE IS INCOMPLETE.");
        return 0;
    }
    char script[SR_UPDATE_PATH_MAX];
#ifdef _WIN32
    snprintf(script, sizeof(script), "%s%cupdate.ps1", tmp, SR_PATH_SEP);
    bool wrote = write_update_script_win(script, tmp, root, target, game_dir,
                                         exe_name, package_mode);
#else
    snprintf(script, sizeof(script), "%s%cupdate.sh", tmp, SR_PATH_SEP);
    bool wrote = write_update_script_posix(script, tmp, root, target, game_dir,
                                           exe_name, package_mode);
#endif
    if (!wrote) {
        remove_temp_dir(tmp);
        install_fail("COULD NOT PREPARE THE UPDATER.");
        return 0;
    }
    SDL_LockMutex(s_lock);
    snprintf(s_update_tmp, sizeof(s_update_tmp), "%s", tmp);
    snprintf(s_update_root, sizeof(s_update_root), "%s", root);
    snprintf(s_update_script, sizeof(s_update_script), "%s", script);
    snprintf(s_update_target, sizeof(s_update_target), "%s", target);
    snprintf(s_update_game, sizeof(s_update_game), "%s", game_dir);
    snprintf(s_update_exe_name, sizeof(s_update_exe_name), "%s", exe_name);
    s_update_package_mode = package_mode;
    snprintf(s_install_status, sizeof(s_install_status),
             "UPDATE READY. RESTARTING...");
    s_install_state = VERSION_UPDATE_INSTALL_READY;
    SDL_UnlockMutex(s_lock);
    return 0;
}


void version_update_install_start(void) {
    if (!s_lock) s_lock = SDL_CreateMutex();
    if (!s_lock) return;
    SDL_LockMutex(s_lock);
    if (s_install_state == VERSION_UPDATE_INSTALL_RUNNING ||
        s_install_state == VERSION_UPDATE_INSTALL_READY) {
        SDL_UnlockMutex(s_lock);
        return;
    }
    if (!s_asset_url[0]) {
        snprintf(s_install_status, sizeof(s_install_status),
                 "NO UPDATE PACKAGE FOUND FOR THIS SYSTEM.");
        s_install_state = VERSION_UPDATE_INSTALL_FAILED;
        SDL_UnlockMutex(s_lock);
        return;
    }
    s_install_state = VERSION_UPDATE_INSTALL_RUNNING;
    snprintf(s_install_status, sizeof(s_install_status), "PREPARING UPDATE...");
    SDL_UnlockMutex(s_lock);
    SDL_Thread *t = SDL_CreateThread(update_install_thread,
                                     "sr-update-install", NULL);
    if (!t) {
        install_fail("COULD NOT START THE UPDATE.");
        return;
    }
    SDL_DetachThread(t);
}

VersionUpdateInstallState version_update_install_state(void) {
    if (!s_lock) return VERSION_UPDATE_INSTALL_IDLE;
    SDL_LockMutex(s_lock);
    VersionUpdateInstallState st = (VersionUpdateInstallState)s_install_state;
    SDL_UnlockMutex(s_lock);
    return st;
}

bool version_update_install_status(char *out, size_t out_size) {
    if (out && out_size) out[0] = '\0';
    if (!s_lock) return false;
    SDL_LockMutex(s_lock);
    bool ok = s_install_status[0] != '\0';
    if (out && out_size) snprintf(out, out_size, "%s", s_install_status);
    SDL_UnlockMutex(s_lock);
    return ok;
}

void version_update_install_reset(void) {
    if (!s_lock) return;
    SDL_LockMutex(s_lock);
    if (s_install_state == VERSION_UPDATE_INSTALL_FAILED ||
        s_install_state == VERSION_UPDATE_INSTALL_IDLE) {
        s_install_state = VERSION_UPDATE_INSTALL_IDLE;
        s_install_status[0] = '\0';
    }
    SDL_UnlockMutex(s_lock);
}

bool version_update_install_restart(void) {
    if (!s_lock) return false;
    char script[SR_UPDATE_PATH_MAX];
    SDL_LockMutex(s_lock);
    if (s_install_state != VERSION_UPDATE_INSTALL_READY) {
        SDL_UnlockMutex(s_lock);
        return false;
    }
    snprintf(script, sizeof(script), "%s", s_update_script);
    SDL_UnlockMutex(s_lock);
    if (!script[0]) return false;
    int rc;
#ifdef _WIN32
    char cmd[SR_UPDATE_PATH_MAX * 2];
    snprintf(cmd, sizeof(cmd),
             "start \"\" /B powershell -NoProfile -ExecutionPolicy Bypass "
             "-WindowStyle Hidden -File \"%s\"", script);
    rc = system(cmd);
#else
    char qscript[SR_UPDATE_PATH_MAX * 2];
    shell_quote(script, qscript, sizeof(qscript));
    char cmd[SR_UPDATE_PATH_MAX * 2 + 128];
    snprintf(cmd, sizeof(cmd),
             "nohup /bin/sh %s </dev/null >/dev/null 2>&1 &", qscript);
    rc = system(cmd);
#endif
    if (rc != 0) {
        install_fail("COULD NOT START THE UPDATER.");
        return false;
    }
    return true;
}
