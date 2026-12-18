#pragma once

/*
 * Alternate (non-wlroots) input backends: GNOME/Mutter, X11 (XTest), and
 * the xdg-desktop-portal RemoteDesktop backend. The public tr_input_*
 * functions forward to these ops when struct tr_input has `alt` set.
 */

#include <stdbool.h>
#include <stdint.h>

typedef struct tr_input_alt_ops_s {
    const char *name;
    void *(*create)(const char *display_id);
    void  (*set_output)(void *impl, const char *display_id);
    void  (*mouse_move)(void *impl, double norm_x, double norm_y);
    void  (*mouse_button)(void *impl, uint32_t button_index, bool down);
    void  (*mouse_wheel)(void *impl, double dx, double dy);
    void  (*key)(void *impl, const char *dom_code, bool down, uint8_t mods);
    void  (*text)(void *impl, const char *utf8);
    void  (*release_all)(void *impl);
    void  (*destroy)(void *impl);
    /* Relative pointer motion in pixels (games with pointer lock); NULL if unsupported. */
    void  (*mouse_move_rel)(void *impl, double dx, double dy);
} tr_input_alt_ops_t;

/* NULL when not compiled in. */
const tr_input_alt_ops_t *tr_input_gnome_ops(void);
const tr_input_alt_ops_t *tr_input_x11_ops(void);
const tr_input_alt_ops_t *tr_input_portal_ops(void);

/* Ops for the active desktop backend, or NULL for the built-in wlroots path. */
const tr_input_alt_ops_t *tr_input_alt_active(void);
