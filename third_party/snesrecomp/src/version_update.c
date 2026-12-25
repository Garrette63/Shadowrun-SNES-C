/*
 * version_update.c — launcher build version and GitHub release update check.
 *
 * The check runs once in a detached background thread so the launcher never
 * blocks on the network. The latest release is read from the project's GitHub
 * API (using curl, falling back to wget / PowerShell); when it is newer than
 * the build version, the launcher shows a clickable "Update Available" link
 * that opens the release page. Offline or failed checks simply report no
 * update and leave the build version visible.
 */
#include "snesrecomp/version_update.h"
#include "snesrecomp/log.h"

#include <SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#define SR_POPEN _popen
#define SR_PCLOSE _pclose
#else
#define SR_POPEN popen
#define SR_PCLOSE pclose
#endif

#define SR_UPDATE_LATEST_API \
    "https://api.github.com/repos/" SHADOWRUN_GITHUB_REPO "/releases/latest"
#define SR_UPDATE_BODY_MAX 65536
#define SR_UPDATE_VERSION_LEN 48
#define SR_UPDATE_URL_LEN 256

/* Check state: 0 = not started, 1 = running, 2 = finished. */
static SDL_mutex *s_lock;
static int s_state;
static bool s_available;
static char s_latest[SR_UPDATE_VERSION_LEN];
static char s_url[SR_UPDATE_URL_LEN];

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
static bool json_string(const char *body, const char *key,
                        char *out, size_t out_size) {
    if (!body || !key || !out || out_size == 0) return false;
    out[0] = '\0';
    char pattern[64];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(body, pattern);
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

static int SDLCALL update_check_thread(void *unused) {
    (void)unused;
    char *body = (char *)malloc(SR_UPDATE_BODY_MAX);
    char latest[SR_UPDATE_VERSION_LEN] = {0};
    char url[SR_UPDATE_URL_LEN] = {0};
    bool available = false;
    if (body && fetch_latest_release(body, SR_UPDATE_BODY_MAX)) {
        if (json_string(body, "tag_name", latest, sizeof(latest)) &&
            json_string(body, "html_url", url, sizeof(url))) {
            const char *local = version_update_local_version();
            if (strcasecmp(latest, local) != 0 &&
                version_is_newer(local, latest))
                available = true;
            SR_LOG_INFO("update: build=%s latest=%s %s (%s)", local, latest,
                        available ? "update available" : "up to date", url);
        }
    }
    free(body);
    SDL_LockMutex(s_lock);
    if (available) {
        s_available = true;
        snprintf(s_latest, sizeof(s_latest), "%s", latest);
        snprintf(s_url, sizeof(s_url), "%s", url);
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
