/*
 * version_update.h — launcher build version and GitHub release update check.
 *
 * The build version matches the GitHub release tag this binary was built from
 * (derived from the repository tag at configure time; override with
 * -DSHADOWRUN_VERSION=...). The update check fetches the latest release from
 * the project's GitHub API in the background and reports whether a newer
 * release is available, together with its release-page URL for the launcher's
 * clickable "Update Available" link.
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
#define SHADOWRUN_VERSION "v1.0.23"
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

/* When an update is available, copy the latest release tag (e.g. "v1.0.24")
 * and its GitHub release-page URL (any output may be NULL) and return true.
 * Returns false otherwise. */
bool version_update_get(char *latest_version, size_t latest_size,
                        char *release_url, size_t url_size);

#ifdef __cplusplus
}
#endif

#endif /* SNESRECOMP_VERSION_UPDATE_H */
