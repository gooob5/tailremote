#pragma once

/*
 * Alternate (non-wlroots) capture backends: GNOME/Mutter, X11 and
 * xdg-desktop-portal (KDE Plasma Wayland).
 * tr_capture_create() picks one through tr_desktop_backend(); the public
 * tr_capture_* functions forward to these ops when cap->alt is set.
 */

#include "tr_capture.h"

typedef struct tr_capture_alt_ops_s {
    const char *name;
    void *(*create)(const char *display_id, int target_fps, tr_frame_cb on_frame, void *userdata);
    int   (*start)(void *impl);
    void  (*stop)(void *impl);
    void  (*set_show_cursor)(void *impl, bool show);
    void  (*request_settle)(void *impl);
    bool  (*get_stats)(void *impl, tr_capture_stats_t *out); /* optional */
    void  (*destroy)(void *impl);
} tr_capture_alt_ops_t;

/* Display management per backend. */
typedef struct {
    int  (*list_displays)(tr_display_t *out, int max_out);
    int  (*ensure_headless)(int width, int height, int fps, float scale, char *out_name, size_t out_cap);
    int  (*remove_headless)(const char *name);
    void (*wake_dpms)(void);
} tr_display_alt_ops_t;

/* NULL when the backend has no implementation compiled in. */
const tr_capture_alt_ops_t *tr_capture_gnome_ops(void);
const tr_display_alt_ops_t *tr_display_gnome_ops(void);
const tr_capture_alt_ops_t *tr_capture_x11_ops(void);
const tr_display_alt_ops_t *tr_display_x11_ops(void);
const tr_capture_alt_ops_t *tr_capture_portal_ops(void);
const tr_display_alt_ops_t *tr_display_portal_ops(void);

/* Ops for the active desktop backend, or NULL for the built-in Hyprland path. */
const tr_capture_alt_ops_t *tr_capture_alt_active(void);
const tr_display_alt_ops_t *tr_display_alt_active(void);
