#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_desktop.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "gnome/tr_mutter.h"
#include "portal/tr_portal.h"


static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_have = false;
static tr_desktop_t g_backend = TR_DESKTOP_HYPRLAND;

static const char *envs(const char *k) {
    const char *v = getenv(k);
    return v ? v : "";
}

tr_desktop_t tr_desktop_backend(void) {
    pthread_mutex_lock(&g_mu);
    if (!g_have) {
        tr_desktop_env_t env;
        memset(&env, 0, sizeof(env));
        env.session_type = envs("XDG_SESSION_TYPE");
        env.current_desktop = envs("XDG_CURRENT_DESKTOP");
        env.override = envs("TAILREMOTE_BACKEND");
        env.hyprland_signature = envs("HYPRLAND_INSTANCE_SIGNATURE")[0] != '\0';
        env.wayland_display = envs("WAYLAND_DISPLAY")[0] != '\0';
        env.x11_display = envs("DISPLAY")[0] != '\0';
#ifdef TAILREMOTE_HAS_GNOME
        env.gnome_built = true;
        if (!env.hyprland_signature) env.mutter_available = tr_mutter_available();
        /* Only probe the portal when nothing more specific applies: the call
         * may D-Bus-activate xdg-desktop-portal. */
        if (!env.hyprland_signature && !env.mutter_available &&
            strcasecmp(env.session_type, "x11") != 0 && env.wayland_display) {
            env.portal_available = tr_portal_available();
        }
#endif
#ifdef TAILREMOTE_HAS_X11
        env.x11_built = true;
#endif
        g_backend = tr_desktop_decide(&env);
        g_have = true;
    }
    tr_desktop_t b = g_backend;
    pthread_mutex_unlock(&g_mu);
    return b;
}

void tr_desktop_reset(void) {
    pthread_mutex_lock(&g_mu);
    g_have = false;
    pthread_mutex_unlock(&g_mu);
}


void tr_desktop_describe(char *out, unsigned cap) {
    if (!out || cap == 0) return;
    const char *st = envs("XDG_SESSION_TYPE");
    const char *cd = envs("XDG_CURRENT_DESKTOP");
    const char *kind = st[0] ? st
                     : envs("WAYLAND_DISPLAY")[0] ? "wayland"
                     : envs("DISPLAY")[0] ? "x11" : "no display";
    snprintf(out, cap, "%s (%s) backend=%s", cd[0] ? cd : "unknown desktop", kind,
             tr_desktop_name(tr_desktop_backend()));
}

bool tr_desktop_supports_virtual_displays(void) {
    switch (tr_desktop_backend()) {
    case TR_DESKTOP_HYPRLAND: return true;
    case TR_DESKTOP_GNOME: {
        /* Mutter creates virtual monitors only as a Wayland compositor. */
        const char *st = getenv("XDG_SESSION_TYPE");
        return !(st && strcasecmp(st, "x11") == 0);
    }
    default: return false;
    }
}
