#pragma once

/*
 * Desktop backend selection.
 *
 * TailRemote originally targeted Hyprland only (wlr-screencopy, wlr virtual
 * pointer, hyprctl). The Ubuntu port adds backends for other desktops; this
 * module decides, once per process, which one drives capture, input, virtual
 * displays and clipboard.
 *
 * Override with TAILREMOTE_BACKEND=hyprland|gnome|x11|portal (useful for testing).
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_DESKTOP_HYPRLAND = 0, /* wlroots protocols + hyprctl (original host) */
    TR_DESKTOP_GNOME    = 1, /* Mutter RemoteDesktop/ScreenCast D-Bus (Wayland and X11) */
    TR_DESKTOP_X11      = 2, /* Generic X11: XShm/XRandR capture + XTest input */
    TR_DESKTOP_PORTAL   = 3, /* xdg-desktop-portal RemoteDesktop+ScreenCast (KDE Plasma Wayland) */
} tr_desktop_t;

typedef struct {
    const char *session_type;    /* XDG_SESSION_TYPE or "" */
    const char *current_desktop; /* XDG_CURRENT_DESKTOP or "" */
    const char *override;        /* TAILREMOTE_BACKEND or "" */
    bool hyprland_signature;     /* HYPRLAND_INSTANCE_SIGNATURE set */
    bool wayland_display;        /* WAYLAND_DISPLAY set */
    bool x11_display;            /* DISPLAY set */
    bool mutter_available;       /* org.gnome.Mutter.RemoteDesktop on session bus */
    bool portal_available;       /* portal RemoteDesktop >= 2 and ScreenCast on session bus */
    bool gnome_built;            /* GNOME backend compiled in */
    bool x11_built;              /* X11 backend compiled in */
} tr_desktop_env_t;

/* Pure decision function (unit-tested). */
tr_desktop_t tr_desktop_decide(const tr_desktop_env_t *env);

/* Cached process-wide backend. */
tr_desktop_t tr_desktop_backend(void);

/* Can the active backend add virtual (headless) outputs? */
bool tr_desktop_supports_virtual_displays(void);

/* Re-evaluate on next tr_desktop_backend() call (e.g. after a session change). */
void tr_desktop_reset(void);

const char *tr_desktop_name(tr_desktop_t d);

/* Human-readable desktop label for status/diagnostics: "GNOME (Wayland)" etc. */
void tr_desktop_describe(char *out, unsigned cap);

#ifdef __cplusplus
}
#endif
