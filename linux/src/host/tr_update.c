#include "tr_update.h"
#include "tr_json.h"
#include "tr_proc.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/evp.h>

typedef struct {
    int parts[4];
    int count;
    char prerelease[64];
} tr_semver_t;

static bool validate_dot_identifiers(const char *s, size_t len) {
    if (!s || len == 0) return false;
    size_t i = 0;
    while (i < len) {
        size_t start = i;
        while (i < len && s[i] != '.') {
            unsigned char c = (unsigned char)s[i];
            if (!(isalnum(c) || c == '-')) return false;
            i++;
        }
        if (i == start) return false;
        if (i < len) {
            i++;
            if (i == len) return false;
        }
    }
    return true;
}

static bool parse_semver_strict(const char *raw, tr_semver_t *out,
                                char *norm_out, size_t norm_cap) {
    if (!raw || !out) return false;
    memset(out, 0, sizeof(*out));
    if (norm_out && norm_cap > 0) norm_out[0] = '\0';

    while (*raw && (*raw == ' ' || *raw == '\t' || *raw == '\r' || *raw == '\n')) {
        raw++;
    }
    if (*raw == 'v' || *raw == 'V') {
        raw++;
    }
    size_t len = strlen(raw);
    while (len > 0 && (raw[len - 1] == ' ' || raw[len - 1] == '\t' ||
                       raw[len - 1] == '\r' || raw[len - 1] == '\n')) {
        len--;
    }
    if (len == 0 || len >= 64) return false;

    size_t core_end = len;
    const char *plus = (const char *)memchr(raw, '+', len);
    if (plus) {
        size_t plus_pos = (size_t)(plus - raw);
        if (!validate_dot_identifiers(raw + plus_pos + 1, len - plus_pos - 1)) return false;
        core_end = plus_pos;
    }

    const char *dash = (const char *)memchr(raw, '-', core_end);
    if (dash) {
        size_t dash_pos = (size_t)(dash - raw);
        size_t pre_len = core_end - dash_pos - 1;
        if (pre_len == 0 || pre_len >= sizeof(out->prerelease) ||
            !validate_dot_identifiers(raw + dash_pos + 1, pre_len)) {
            return false;
        }
        memcpy(out->prerelease, raw + dash_pos + 1, pre_len);
        out->prerelease[pre_len] = '\0';
        core_end = dash_pos;
    }

    if (core_end == 0) return false;

    int part_idx = 0;
    size_t i = 0;
    while (i < core_end) {
        if (part_idx >= 4) return false;
        size_t start = i;
        int val = 0;
        while (i < core_end && raw[i] != '.') {
            if (raw[i] < '0' || raw[i] > '9') return false;
            if (val > 999999) return false;
            val = val * 10 + (raw[i] - '0');
            i++;
        }
        if (i == start) return false;
        out->parts[part_idx++] = val;
        if (i < core_end) {
            i++;
            if (i == core_end) return false;
        }
    }

    if (part_idx < 2) return false;
    out->count = part_idx;

    if (norm_out && norm_cap > 0) {
        size_t copy_len = len < norm_cap - 1 ? len : norm_cap - 1;
        memcpy(norm_out, raw, copy_len);
        norm_out[copy_len] = '\0';
    }
    return true;
}

static bool is_all_digits(const char *s, size_t len) {
    if (len == 0) return false;
    for (size_t i = 0; i < len; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return true;
}

static int compare_numeric_ident(const char *a, size_t alen, const char *b, size_t blen) {
    while (alen > 1 && *a == '0') { a++; alen--; }
    while (blen > 1 && *b == '0') { b++; blen--; }
    if (alen != blen) return alen > blen ? 1 : -1;
    int cmp = memcmp(a, b, alen);
    return cmp > 0 ? 1 : (cmp < 0 ? -1 : 0);
}

static int compare_prerelease(const char *a, const char *b) {
    const char *pa = a;
    const char *pb = b;
    while (*pa && *pb) {
        const char *da = strchr(pa, '.');
        const char *db = strchr(pb, '.');
        size_t alen = da ? (size_t)(da - pa) : strlen(pa);
        size_t blen = db ? (size_t)(db - pb) : strlen(pb);

        bool anum = is_all_digits(pa, alen);
        bool bnum = is_all_digits(pb, blen);
        int cmp = 0;
        if (anum && bnum) {
            cmp = compare_numeric_ident(pa, alen, pb, blen);
        } else if (anum != bnum) {
            cmp = anum ? -1 : 1;
        } else {
            size_t min_len = alen < blen ? alen : blen;
            cmp = memcmp(pa, pb, min_len);
            if (cmp == 0 && alen != blen) {
                cmp = alen > blen ? 1 : -1;
            }
        }
        if (cmp != 0) return cmp > 0 ? 1 : -1;

        pa = da ? (da + 1) : (pa + alen);
        pb = db ? (db + 1) : (pb + blen);
    }
    if (*pa) return 1;
    if (*pb) return -1;
    return 0;
}

bool tr_update_semver_is_newer(const char *remote, const char *local) {
    tr_semver_t r, l;
    if (!parse_semver_strict(remote, &r, NULL, 0)) return false;
    if (!parse_semver_strict(local, &l, NULL, 0)) return false;

    for (int i = 0; i < 4; ++i) {
        if (r.parts[i] != l.parts[i]) {
            return r.parts[i] > l.parts[i];
        }
    }
    bool r_pre = r.prerelease[0] != '\0';
    bool l_pre = l.prerelease[0] != '\0';
    if (!r_pre && !l_pre) return false;
    if (!r_pre && l_pre) return true;
    if (r_pre && !l_pre) return false;
    return compare_prerelease(r.prerelease, l.prerelease) > 0;
}

bool tr_update_is_safe_url(const char *url) {
    if (!url) return false;
    size_t prefix = 0;
    if (strncmp(url, "https://", 8) == 0) {
        prefix = 8;
    } else if (strncmp(url, "http://", 7) == 0) {
        prefix = 7;
    } else {
        return false;
    }
    size_t len = strlen(url);
    if (len <= prefix || len >= 312) return false;
    for (size_t i = prefix; i < len; ++i) {
        unsigned char c = (unsigned char)url[i];
        if (c <= 0x20 || c >= 0x7F) return false;
        switch (c) {
        case '\'': case '"': case '`': case '$': case ';': case '|':
        case '&':  case '<': case '>': case '(': case ')': case '\\':
        case '{':  case '}': case '*': case '[': case ']':
            return false;
        default:
            break;
        }
    }
    return true;
}

#define TR_UPDATE_GH_PREFIX "https://github.com/" TR_UPDATE_REPO "/releases/download/"

bool tr_update_is_trusted_pkg_url(const char *url) {
    if (!tr_update_is_safe_url(url)) return false;
    if (strncmp(url, TR_UPDATE_GH_PREFIX, sizeof(TR_UPDATE_GH_PREFIX) - 1) == 0) return true;
#if !defined(TR_UPDATE_FORK)
    if (strncmp(url, "https://dl.tailremote.com/releases/", 35) == 0) return true;
#endif
    return false;
}

static bool is_trusted_pkg_url(const char *url) {
    return tr_update_is_trusted_pkg_url(url);
}

static bool copy_sha256_hex(const char *in, char out[65]) {
    out[0] = '\0';
    if (!in || strlen(in) != 64) return false;
    for (int i = 0; i < 64; i++) {
        unsigned char c = (unsigned char)in[i];
        if (!isxdigit(c)) return false;
        out[i] = (char)tolower(c);
    }
    out[64] = '\0';
    return true;
}

tr_pkg_format_t tr_update_pkg_format(void) {
#if defined(TAILREMOTE_PACKAGE_DEB)
    return TR_PKG_DEB;
#else
    return TR_PKG_ARCH;
#endif
}

const char *tr_update_platform_key(tr_pkg_format_t fmt) {
    if (fmt == TR_PKG_DEB) {
        /* Packages differ per Ubuntu release (library sonames), so a .deb
         * built for one release only follows that release's entry. */
#if defined(TAILREMOTE_DEB_RELEASE) && defined(__aarch64__)
        return "linux-deb-ubuntu" TAILREMOTE_DEB_RELEASE "-arm64";
#elif defined(TAILREMOTE_DEB_RELEASE)
        return "linux-deb-ubuntu" TAILREMOTE_DEB_RELEASE "-amd64";
#elif defined(__aarch64__)
        return "linux-deb-arm64";
#else
        return "linux-deb-amd64";
#endif
    }
    /* Upstream only publishes x86_64 Arch packages; keep the original key. */
    return "linux-arch-x86_64";
}

bool tr_update_parse_manifest(const char *json, size_t json_len,
                              const char *current_version,
                              tr_update_info_t *out) {
    return tr_update_parse_manifest_for(tr_update_pkg_format(), json, json_len, current_version, out);
}

bool tr_update_parse_manifest_for(tr_pkg_format_t fmt, const char *json, size_t json_len,
                                  const char *current_version,
                                  tr_update_info_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (current_version && current_version[0]) {
        snprintf(out->current, sizeof(out->current), "%s", current_version);
    }
    if (!json || json_len == 0) return false;

    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!root || !tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    const tr_jv_t *platforms = tr_jv_get(root, "platforms");
    const tr_jv_t *linux_plat = tr_jv_is_obj(platforms)
                                    ? tr_jv_get(platforms, tr_update_platform_key(fmt))
                                    : NULL;

    const char *raw_ver = NULL;
    if (tr_jv_is_obj(linux_plat)) {
        const char *pv = tr_jv_str(tr_jv_get(linux_plat, "version"), NULL);
        if (pv && pv[0]) raw_ver = pv;
    }
    if (!raw_ver) {
        const char *tv = tr_jv_str(tr_jv_get(root, "version"), NULL);
        if (tv && tv[0]) raw_ver = tv;
    }

    tr_semver_t parsed_ver;
    char norm_ver[64];
    if (!raw_ver || !parse_semver_strict(raw_ver, &parsed_ver, norm_ver, sizeof(norm_ver))) {
        tr_json_free(root);
        return false;
    }

    snprintf(out->latest, sizeof(out->latest), "%s", norm_ver);
    out->available = current_version && tr_update_semver_is_newer(norm_ver, current_version);

    const char *notes = tr_jv_str(tr_jv_get(root, "notes"), NULL);
    if (notes && notes[0]) {
        snprintf(out->notes, sizeof(out->notes), "%s", notes);
    }

    const char *rel_url = tr_jv_str(tr_jv_get(root, "releaseUrl"), NULL);
    if (rel_url && tr_update_is_safe_url(rel_url)) {
        snprintf(out->release_url, sizeof(out->release_url), "%s", rel_url);
    } else {
        snprintf(out->release_url, sizeof(out->release_url),
                 "https://github.com/" TR_UPDATE_REPO "/releases/tag/v%s", norm_ver);
    }

    if (tr_jv_is_obj(linux_plat)) {
        const char *pkg = NULL;
        const tr_jv_t *urls = tr_jv_get(linux_plat, "urls");
        if (tr_jv_is_arr(urls) && tr_jv_len(urls) > 0) {
            pkg = tr_jv_str(tr_jv_at(urls, 0), NULL);
        }
        if (!pkg || !pkg[0]) {
            pkg = tr_jv_str(tr_jv_get(linux_plat, "url"), NULL);
        }
        if (pkg && tr_update_is_safe_url(pkg)) {
            snprintf(out->pkg_url, sizeof(out->pkg_url), "%s", pkg);
        }
        (void)copy_sha256_hex(tr_jv_str(tr_jv_get(linux_plat, "sha256"), NULL), out->pkg_sha256);
    }

    tr_json_free(root);
    return true;
}

bool tr_update_format_command(const char *latest_version, const char *pkg_url,
                              char *out, size_t cap) {
    return tr_update_format_command_for(tr_update_pkg_format(), latest_version, pkg_url, out, cap);
}

bool tr_update_format_command_for(tr_pkg_format_t fmt, const char *latest_version,
                                  const char *pkg_url, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';

    tr_semver_t parsed;
    char norm_ver[64];
    if (!latest_version || !parse_semver_strict(latest_version, &parsed, norm_ver, sizeof(norm_ver))) {
        return false;
    }

    if (fmt == TR_PKG_DEB) {
        /* No guessed asset names: only a trusted URL from the manifest. The
         * URL passed tr_update_is_safe_url (no quotes/metacharacters). */
        if (!pkg_url || !is_trusted_pkg_url(pkg_url)) return false;
        size_t ul = strlen(pkg_url);
        if (ul < 5 || strcmp(pkg_url + ul - 4, ".deb") != 0) return false;
        /* `tailremote update` fetches the manifest again and verifies the
         * package's SHA-256 before apt sees it. */
        int n = snprintf(out, cap, "tailremote update");
        return n > 0 && (size_t)n < cap;
    }

    char url_buf[320];
    if (pkg_url && is_trusted_pkg_url(pkg_url)) {
        snprintf(url_buf, sizeof(url_buf), "%s", pkg_url);
    } else {
        snprintf(url_buf, sizeof(url_buf),
                 "https://github.com/" TR_UPDATE_REPO "/releases/download/v%s/tailremote-%s-1-x86_64.pkg.tar.zst",
                 norm_ver, norm_ver);
    }

    int n = snprintf(out, cap,
                     "sudo pacman -U '%s' && systemctl --user restart tailremote-host.service",
                     url_buf);
    return n > 0 && (size_t)n < cap;
}

bool tr_update_build_terminal_argv(const char *term, const char *cmd, const char *script,
                                   const char *argv_out[8]) {
    if (!term || !term[0] || !cmd || !cmd[0] || !script || !script[0] || !argv_out) {
        return false;
    }
    int argc = 0;
    if (strcmp(term, "omarchy-launch-floating-terminal-with-presentation") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = cmd;
        argv_out[argc] = NULL;
        return true;
    }
    if (strcmp(term, "xdg-terminal-exec") == 0 || strcmp(term, "foot") == 0) {
        argv_out[argc++] = term;
    } else if (strcmp(term, "ghostty") == 0 || strcmp(term, "alacritty") == 0 ||
               strcmp(term, "konsole") == 0 || strcmp(term, "xterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-e";
    } else if (strcmp(term, "kitty") == 0 || strcmp(term, "gnome-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "--";
    } else if (strcmp(term, "wezterm") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "start";
        argv_out[argc++] = "--";
    } else if (strcmp(term, "xfce4-terminal") == 0) {
        argv_out[argc++] = term;
        argv_out[argc++] = "-x";
    } else {
        return false;
    }
    argv_out[argc++] = "bash";
    argv_out[argc++] = "-c";
    argv_out[argc++] = script;
    argv_out[argc] = NULL;
    return true;
}

bool tr_update_launch_terminal(const char *latest_version, const char *pkg_url) {
    char cmd[768];
    if (!tr_update_format_command(latest_version, pkg_url, cmd, sizeof(cmd))) {
        return false;
    }
    char script[900];
    int sn = snprintf(script, sizeof(script),
                      "%s || { echo ''; read -rp 'Press Enter to close...'; }",
                      cmd);
    if (sn <= 0 || (size_t)sn >= sizeof(script)) return false;

    static const char *const k_terms[] = {
        "omarchy-launch-floating-terminal-with-presentation",
        "xdg-terminal-exec",
        "ghostty",
        "alacritty",
        "kitty",
        "foot",
        "wezterm",
        "gnome-terminal",
        "konsole",
        "xfce4-terminal",
        "xterm",
        NULL
    };
    for (size_t i = 0; k_terms[i]; ++i) {
        if (!tr_proc_find_in_path(k_terms[i])) continue;
        const char *argv[8];
        if (!tr_update_build_terminal_argv(k_terms[i], cmd, script, argv)) continue;
        if (tr_proc_spawn_detached_check(argv, NULL, 250) == 0) {
            return true;
        }
    }
    return false;
}

bool tr_update_fetch(const char *current_version, const atomic_bool *stop_flag,
                     tr_update_info_t *out) {
    if (!out || !current_version || !current_version[0]) return false;
    if (stop_flag && atomic_load(stop_flag)) return false;

    const char *url = getenv("TAILREMOTE_UPDATE_URL");
    if (!url || !url[0]) {
        url = TR_UPDATE_DEFAULT_URL;
    }
    if (!tr_update_is_safe_url(url)) return false;

    char ua[96];
    snprintf(ua, sizeof(ua), "TailRemote-Updater/%s", current_version);

    const char *argv[] = {
        "curl",
        "-fsSL",
        "--max-time", "8",
        "--connect-timeout", "5",
        "-H", "Accept: application/json",
        "-H", "Cache-Control: no-cache",
        "-A", ua,
        "--", url,
        NULL
    };

    char *body = NULL;
    size_t body_len = 0;
    int exit_code = -1;
    if (tr_proc_capture_cancellable(argv, 10000, 256 * 1024, false, stop_flag,
                                    &body, &body_len, &exit_code) != 0) {
        free(body);
        return false;
    }
    if (exit_code != 0 || !body || body_len == 0) {
        free(body);
        return false;
    }

    bool ok = tr_update_parse_manifest(body, body_len, current_version, out);
    free(body);
    return ok;
}

/* ---- `tailremote update` ---- */

static int run_interactive(const char *const *argv) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static bool sha256_file_hex(const char *path, char out[65]) {
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    bool ok = ctx && EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1;
    unsigned char buf[65536];
    ssize_t n;
    while (ok && (n = read(fd, buf, sizeof(buf))) != 0) {
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        ok = EVP_DigestUpdate(ctx, buf, (size_t)n) == 1;
    }
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    if (ok) ok = EVP_DigestFinal_ex(ctx, md, &mdlen) == 1 && mdlen == 32;
    EVP_MD_CTX_free(ctx);
    close(fd);
    if (!ok) return false;
    for (unsigned int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", md[i]);
    return true;
}

int tr_update_cli(const char *current_version, bool check_only) {
    tr_update_info_t info;
    if (!tr_update_fetch(current_version, NULL, &info)) {
        fprintf(stderr, "Could not check for updates (network error or no update information).\n");
        return 1;
    }
    printf("Installed: %s\nLatest:    %s\n", current_version, info.latest);
    if (!info.available) {
        printf("TailRemote is up to date.\n");
        return 0;
    }
    if (check_only) {
        printf("Update available: run 'tailremote update'.\n");
        if (info.release_url[0]) printf("Release notes: %s\n", info.release_url);
        return 0;
    }
    if (tr_update_pkg_format() != TR_PKG_DEB) {
        char cmd[768];
        if (!tr_update_format_command(info.latest, info.pkg_url, cmd, sizeof(cmd))) {
            fprintf(stderr, "No update command available for this package.\n");
            return 1;
        }
        printf("Run: %s\n", cmd);
        return 0;
    }

    const char *url = info.pkg_url;
    size_t ul = strlen(url);
    if (!is_trusted_pkg_url(url) || ul < 5 || strcmp(url + ul - 4, ".deb") != 0) {
        fprintf(stderr, "The update information has no trusted package for %s.\n",
                tr_update_platform_key(TR_PKG_DEB));
        return 1;
    }
    if (!info.pkg_sha256[0]) {
        fprintf(stderr, "The update information has no SHA-256 for the package; not installing it.\n");
        return 1;
    }

    char dir[] = "/tmp/tailremote-update.XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    char file[sizeof(dir) + 32];
    snprintf(file, sizeof(file), "%s/tailremote.deb", dir);
    int rc = 1;

    printf("Downloading %s\n", url);
    fflush(stdout);
    const char *curl_argv[] = {
        "curl", "-fL", "--proto", "=https", "--proto-redir", "=https",
        "--connect-timeout", "10", "--max-time", "600", "-#", "-o", file, "--", url, NULL
    };
    char got[65];
    if (run_interactive(curl_argv) != 0) {
        fprintf(stderr, "Download failed.\n");
    } else if (!sha256_file_hex(file, got)) {
        fprintf(stderr, "Could not read the downloaded package.\n");
    } else if (strcmp(got, info.pkg_sha256) != 0) {
        fprintf(stderr, "Checksum mismatch: expected %s, got %s. Not installing.\n",
                info.pkg_sha256, got);
    } else {
        printf("Checksum OK (%s)\nInstalling TailRemote %s with apt (sudo may ask for your password)\n",
               got, info.latest);
        fflush(stdout);
        /* apt's sandbox user must be able to read the file. */
        (void)chmod(dir, 0755);
        (void)chmod(file, 0644);
        const char *apt_argv[] = {
            "sudo", "env", "DEBIAN_FRONTEND=noninteractive", "NEEDRESTART_SUSPEND=1",
            "apt-get", "install", "-y", "-qq", "-o", "Dpkg::Use-Pty=0", file, NULL
        };
        if (run_interactive(apt_argv) != 0) {
            fprintf(stderr, "apt-get install failed.\n");
        } else {
            rc = 0;
            const char *restart_argv[] = {
                "systemctl", "--user", "try-restart", "tailremote-host.service", NULL
            };
            (void)run_interactive(restart_argv);
            printf("Updated to TailRemote %s.\n", info.latest);
        }
    }
    unlink(file);
    rmdir(dir);
    return rc;
}
