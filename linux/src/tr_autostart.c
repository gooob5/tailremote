#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_autostart.h"

#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "tr_desktop.h"
#include "tr_proc.h"

static bool file_exists(const char *p) {
    struct stat sb;
    return stat(p, &sb) == 0 && S_ISREG(sb.st_mode);
}

static bool unit_installed(void) {
    static const char *sys_dirs[] = {
        "/usr/lib/systemd/user/" TR_SYSTEMD_UNIT,
        "/lib/systemd/user/" TR_SYSTEMD_UNIT,
        "/usr/local/lib/systemd/user/" TR_SYSTEMD_UNIT,
        "/etc/systemd/user/" TR_SYSTEMD_UNIT,
        NULL,
    };
    for (int i = 0; sys_dirs[i]; i++) {
        if (file_exists(sys_dirs[i])) return true;
    }
    char p[PATH_MAX];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(p, sizeof(p), "%s/systemd/user/%s", xdg, TR_SYSTEMD_UNIT);
    else if (home && home[0]) snprintf(p, sizeof(p), "%s/.config/systemd/user/%s", home, TR_SYSTEMD_UNIT);
    else return false;
    return file_exists(p);
}

bool tr_autostart_uses_systemd(void) {
    if (tr_desktop_backend() == TR_DESKTOP_HYPRLAND) return false;
    return unit_installed() && tr_proc_find_in_path("systemctl");
}


static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int64_t g_cached_ms;
static bool g_cached;

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

bool tr_autostart_systemd_enabled(void) {
    /* /api/status asks often; cache for 10 s instead of forking systemctl each time. */
    pthread_mutex_lock(&g_mu);
    if (g_cached_ms && now_ms() - g_cached_ms < 10000) {
        bool v = g_cached;
        pthread_mutex_unlock(&g_mu);
        return v;
    }
    pthread_mutex_unlock(&g_mu);
    const char *argv[] = { "systemctl", "--user", "is-enabled", TR_SYSTEMD_UNIT, NULL };
    char *out = NULL;
    int code = -1;
    bool on = false;
    if (tr_proc_capture(argv, 3000, 4096, false, &out, NULL, &code) == 0) {
        on = tr_autostart_parse_is_enabled(out);
    }
    free(out);
    pthread_mutex_lock(&g_mu);
    g_cached = on;
    g_cached_ms = now_ms();
    pthread_mutex_unlock(&g_mu);
    return on;
}

bool tr_autostart_systemd_set(bool enable) {
    const char *argv[] = { "systemctl", "--user", enable ? "enable" : "disable", TR_SYSTEMD_UNIT, NULL };
    int code = -1;
    pthread_mutex_lock(&g_mu);
    g_cached_ms = 0; /* invalidate */
    pthread_mutex_unlock(&g_mu);
    if (tr_proc_capture(argv, 10000, 16384, true, NULL, NULL, &code) != 0) return false;
    return code == 0;
}
