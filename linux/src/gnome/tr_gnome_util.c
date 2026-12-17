/*
 * Pure helpers of the Ubuntu desktop backends, kept free of D-Bus/PipeWire so
 * they build in every configuration and are unit-tested (test_ubuntu_units).
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>

#include "tr_autostart.h"
#include "tr_desktop.h"
#include "gnome/tr_clipboard_gnome.h"
#include "gnome/tr_mutter.h"
#include "input/tr_input_gnome.h"

static bool list_has(const char *list, const char *want) {
    size_t n = strlen(want);
    const char *p = list;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, want, n) == 0) return true;
        p = e ? e + 1 : NULL;
    }
    return false;
}

const char *tr_clipboard_pick_mime(const char *offered, const char *hint) {
    if (!offered) return NULL;
    if (hint && hint[0] && list_has(offered, hint)) return hint;
    static const char *order[] = {
        "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", "image/png", NULL,
    };
    for (int i = 0; order[i]; i++) {
        if (list_has(offered, order[i])) return order[i];
    }
    return NULL;
}

uint32_t tr_keysym_from_codepoint(uint32_t cp) {
    if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    switch (cp) {
    case '\n': case '\r': return 0xff0d; /* Return */
    case '\t': return 0xff09;            /* Tab */
    case '\b': return 0xff08;            /* BackSpace */
    case 0x1b: return 0xff1b;            /* Escape */
    case 0x7f: return 0xffff;            /* Delete */
    default: break;
    }
    if (cp < 0x20) return 0;
    /* Latin-1 keysyms equal their code point. */
    if ((cp >= 0x20 && cp <= 0x7e) || (cp >= 0xa0 && cp <= 0xff)) return cp;
    /* Everything else uses the Unicode keysym range. */
    return 0x01000000u | cp;
}

size_t tr_utf8_next(const char *s, size_t len, uint32_t *cp_out) {
    if (!s || len == 0) return 0;
    const unsigned char *u = (const unsigned char *)s;
    uint32_t cp;
    size_t n;
    if (u[0] < 0x80) { cp = u[0]; n = 1; }
    else if ((u[0] & 0xE0) == 0xC0) { cp = u[0] & 0x1F; n = 2; }
    else if ((u[0] & 0xF0) == 0xE0) { cp = u[0] & 0x0F; n = 3; }
    else if ((u[0] & 0xF8) == 0xF0) { cp = u[0] & 0x07; n = 4; }
    else { if (cp_out) *cp_out = 0; return 1; }
    if (n > len) { if (cp_out) *cp_out = 0; return 1; }
    for (size_t i = 1; i < n; i++) {
        if ((u[i] & 0xC0) != 0x80) { if (cp_out) *cp_out = 0; return 1; }
        cp = (cp << 6) | (u[i] & 0x3F);
    }
    /* Reject overlong encodings, UTF-16 surrogates and values past U+10FFFF;
     * the whole malformed sequence is consumed and yields cp 0 (dropped). */
    if ((n == 2 && cp < 0x80) || (n == 3 && cp < 0x800) || (n == 4 && cp < 0x10000)) cp = 0;
    if ((cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) cp = 0;
    if (cp_out) *cp_out = cp;
    return n;
}

#define TR_BTN_LEFT    0x110
#define TR_BTN_RIGHT   0x111
#define TR_BTN_MIDDLE  0x112
#define TR_BTN_SIDE    0x113
#define TR_BTN_EXTRA   0x114

int32_t tr_mutter_button_code(uint32_t button_index) {
    switch (button_index) {
    case 0: return TR_BTN_LEFT;
    case 1: return TR_BTN_MIDDLE;
    case 2: return TR_BTN_RIGHT;
    case 3: return TR_BTN_SIDE;
    case 4: return TR_BTN_EXTRA;
    default: return -1;
    }
}

tr_desktop_t tr_desktop_decide(const tr_desktop_env_t *env) {
    if (!env) return TR_DESKTOP_HYPRLAND;
    const char *ov = env->override ? env->override : "";
    if (strcasecmp(ov, "hyprland") == 0 || strcasecmp(ov, "wlroots") == 0) return TR_DESKTOP_HYPRLAND;
    if (strcasecmp(ov, "gnome") == 0 && env->gnome_built) return TR_DESKTOP_GNOME;
    if (strcasecmp(ov, "x11") == 0 && env->x11_built) return TR_DESKTOP_X11;
    if (strcasecmp(ov, "portal") == 0 && env->gnome_built) return TR_DESKTOP_PORTAL;

    if (env->hyprland_signature) return TR_DESKTOP_HYPRLAND;

    /* Mutter serves both GNOME Wayland and GNOME X11 sessions (incl. Ubuntu's
     * "ubuntu:GNOME" desktop); when its RemoteDesktop API is on the bus, use it. */
    if (env->gnome_built && env->mutter_available) return TR_DESKTOP_GNOME;

    const char *st = env->session_type ? env->session_type : "";
    bool x11_session = strcasecmp(st, "x11") == 0 || (!env->wayland_display && env->x11_display);
    if (x11_session && env->x11_built && env->x11_display) return TR_DESKTOP_X11;

    /* Other Wayland compositors (KDE Plasma): the portal, when it offers
     * RemoteDesktop. wlroots compositors without it keep the original
     * wlroots-protocol path. */
    if (!x11_session && env->gnome_built && env->portal_available) return TR_DESKTOP_PORTAL;

    return TR_DESKTOP_HYPRLAND;
}

const char *tr_desktop_name(tr_desktop_t d) {
    switch (d) {
    case TR_DESKTOP_HYPRLAND: return "hyprland";
    case TR_DESKTOP_GNOME: return "gnome";
    case TR_DESKTOP_X11: return "x11";
    case TR_DESKTOP_PORTAL: return "portal";
    }
    return "unknown";
}

bool tr_autostart_parse_is_enabled(const char *out) {
    if (!out) return false;
    while (*out == ' ' || *out == '\t' || *out == '\n') out++;
    /* "enabled" or "enabled-runtime"; not "disabled", "static", "masked", ... */
    return strncmp(out, "enabled", 7) == 0;
}
