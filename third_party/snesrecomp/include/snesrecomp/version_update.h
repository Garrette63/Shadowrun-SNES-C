/*
 * version_update.h — launcher build version and GitHub release update check.
 *
 * The build version matches the GitHub release tag this binary was built from
 * (derived from the repository tag at configure time; override with
 * -DSHADOWRUN_VERSION=...). The update check fetches the latest release from
 * the project's GitHub API in the background and reports whether a newer
 * release is available, together with its release-page URL for the launcher's
 * clickable "Update Available" link, or whether the build is already up to
 * date.
 */
#ifndef SNESRECOMP_VERSION_UPDATE_H
#define SNESRECOMP_VERSION_UPDATE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fallback build version when no tag/override was provided at configure time.
 * Keep in sync with the latest GitHub release tag. */
#ifndef SHADOWRUN_VERSION
#define SHADOWRUN_VERSION "v1.0.32"
#endif

/* GitHub project whose releases are checked. */
#define SHADOWRUN_GITHUB_REPO "Garrette63/Shadowrun-SNES-C"
#define SHADOWRUN_RELEASES_URL \
    "https://github.com/" SHADOWRUN_GITHUB_REPO "/releases"

/* Build version shown by the launcher (e.g. "v1.0.23"). */
const char *version_update_local_version(void);

/* Start the one-time background check for a newer GitHub release. Safe to
 * call repeatedly. Set SMK_NO_UPDATE_CHECK=1 to skip the network request. */
void version_update_check_start(void);

/* True once a newer GitHub release than the local build is known. */
bool version_update_is_available(void);

/* True once a successful GitHub release check confirms this build is current.
 * Offline, failed, or skipped checks report false. */
bool version_update_is_up_to_date(void);

/* When an update is available, copy the latest release tag (e.g. "v1.0.24")
 * and its GitHub release-page URL (any output may be NULL) and return true.
 * Returns false otherwise. */
bool version_update_get(char *latest_version, size_t latest_size,
                        char *release_url, size_t url_size);

/* When an update is available, copy the download URL of the release asset
 * matching this platform (e.g. shadowrun-native-linux-x86_64.tar.gz) and
 * return true. Returns false when the release has no matching asset. */
bool version_update_get_asset_url(char *asset_url, size_t url_size);

/* Self-update installation state. */
typedef enum VersionUpdateInstallState {
    VERSION_UPDATE_INSTALL_IDLE = 0,
    VERSION_UPDATE_INSTALL_RUNNING,
    VERSION_UPDATE_INSTALL_READY,
    VERSION_UPDATE_INSTALL_FAILED
} VersionUpdateInstallState;

/* Start downloading, staging, and manifest-verifying the available update in a
 * background thread. The staged files are not applied until
 * version_update_install_restart() is called. Safe to call repeatedly; ignored
 * while running or ready. */
void version_update_install_start(void);

/* Current self-update state. */
VersionUpdateInstallState version_update_install_state(void);

/* Copy the current self-update status or error text (may be empty). */
bool version_update_install_status(char *out, size_t out_size);

/* Clear a failed/idle install state so the popup can offer the choice again. */
void version_update_install_reset(void);

/* Once READY, launch the detached updater that waits for this process to exit,
 * backs up and replaces only program files (never saves/config/extracted data),
 * re-verifies the installed files against the update manifest, rolls back on
 * failure, and restarts the game. Returns true when the updater was launched. */
bool version_update_install_restart(void);

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_VERSION_UPDATE_H */
