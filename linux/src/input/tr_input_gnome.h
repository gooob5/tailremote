#pragma once

/*
 * GNOME input backend: injects pointer / keyboard / text through the Mutter
 * RemoteDesktop session that streams the target display (see tr_mutter.h).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct tr_input_gnome tr_input_gnome_t;

tr_input_gnome_t *tr_input_gnome_create(const char *display_id);
void tr_input_gnome_set_output(tr_input_gnome_t *g, const char *display_id);
void tr_input_gnome_mouse_move(tr_input_gnome_t *g, double nx, double ny);
void tr_input_gnome_mouse_button(tr_input_gnome_t *g, uint32_t button_index, bool down);
void tr_input_gnome_mouse_wheel(tr_input_gnome_t *g, double dx, double dy);
void tr_input_gnome_key(tr_input_gnome_t *g, const char *dom_code, bool down, uint8_t mods);
void tr_input_gnome_text(tr_input_gnome_t *g, const char *utf8);
void tr_input_gnome_release_all(tr_input_gnome_t *g);
void tr_input_gnome_destroy(tr_input_gnome_t *g);

/* Pure helpers (unit-tested). */
/* Unicode code point -> X keysym (xkbcommon rules). 0 for invalid. */
uint32_t tr_keysym_from_codepoint(uint32_t cp);
/* Decode one UTF-8 sequence; returns bytes consumed (0 at end / invalid -> skips 1). */
size_t tr_utf8_next(const char *s, size_t len, uint32_t *cp_out);
