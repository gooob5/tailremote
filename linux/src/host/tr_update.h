#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Release repository whose packages updates may come from. A build for
 * another repository (a fork that publishes its own releases) sets
 * TR_UPDATE_REPO at configure time (TAILREMOTE_UPDATE_REPO); it then reads
 * that repository's latest.json and trusts only its release downloads. */
#define TR_UPDATE_UPSTREAM_REPO "LewisOrton/tailremote"
#ifndef TR_UPDATE_REPO
#define TR_UPDATE_REPO TR_UPDATE_UPSTREAM_REPO
#endif
#if defined(TR_UPDATE_FORK)
#define TR_UPDATE_DEFAULT_URL "https://github.com/" TR_UPDATE_REPO "/releases/latest/download/latest.json"
#else
#define TR_UPDATE_DEFAULT_URL "https://updates.tailremote.com/latest.json"
#endif

typedef struct {
    bool available;
    char current[64];
    char latest[64];
    char notes[512];
    char release_url[320];
    char pkg_url[320];
    char pkg_sha256[65]; /* lowercase hex from the manifest, or "" */
} tr_update_info_t;

/* Packaging the running binary was built for (TAILREMOTE_PACKAGE_FORMAT). */
typedef enum {
    TR_PKG_ARCH = 0, /* pacman .pkg.tar.zst (default, upstream) */
    TR_PKG_DEB = 1,  /* Ubuntu/Debian .deb via apt */
} tr_pkg_format_t;

tr_pkg_format_t tr_update_pkg_format(void);
/* Manifest platform key for a format on this CPU, e.g. "linux-arch-x86_64", "linux-deb-amd64". */
const char *tr_update_platform_key(tr_pkg_format_t fmt);

/* Strict semver comparison: returns true iff remote and local are valid semver and remote > local. */
bool tr_update_semver_is_newer(const char *remote, const char *local);

/* Return true if url is a safe http(s) URL without whitespace or shell metacharacters. */
bool tr_update_is_safe_url(const char *url);

/*
 * Parse a latest.json manifest and compare against current_version.
 * Returns true if JSON is a valid manifest with a valid semver version (setting out->available
 * accordingly), or false on malformed JSON or missing/invalid version.
 */
bool tr_update_parse_manifest(const char *json, size_t json_len,
                              const char *current_version,
                              tr_update_info_t *out);

/* Format the Arch/Omarchy pacman upgrade command for an available update. */
bool tr_update_format_command(const char *latest_version, const char *pkg_url,
                              char *out, size_t cap);

/* Build argv[] for a known terminal launcher; returns false if term is unrecognized. */
bool tr_update_build_terminal_argv(const char *term, const char *cmd, const char *script,
                                   const char *argv_out[8]);

/* Launch a native terminal running the upgrade command. Returns false if no terminal is available. */
bool tr_update_launch_terminal(const char *latest_version, const char *pkg_url);

/* Fetch and parse the update manifest (respecting TAILREMOTE_UPDATE_URL and optional stop_flag). */
bool tr_update_fetch(const char *current_version, const atomic_bool *stop_flag,
                     tr_update_info_t *out);

/* Format-explicit variants (the plain functions use tr_update_pkg_format()). */
bool tr_update_parse_manifest_for(tr_pkg_format_t fmt, const char *json, size_t json_len,
                                  const char *current_version, tr_update_info_t *out);
/*
 * DEB: requires a trusted pkg_url (no release asset naming is guessed); the
 * command is `tailremote update`, which re-reads the manifest, downloads the
 * package and checks its SHA-256 before installing it with apt.
 */
bool tr_update_format_command_for(tr_pkg_format_t fmt, const char *latest_version,
                                  const char *pkg_url, char *out, size_t cap);

/* True if url is a release download of TR_UPDATE_REPO (or upstream's mirror
 * in upstream builds). */
bool tr_update_is_trusted_pkg_url(const char *url);

/*
 * `tailremote update [--check]`: check the manifest and, for .deb builds,
 * download the package, verify its SHA-256 against the manifest and install
 * it with `sudo apt-get install`, then restart the user service. Arch builds
 * print the pacman command. Returns a process exit status.
 */
int tr_update_cli(const char *current_version, bool check_only);

#ifdef __cplusplus
}
#endif
