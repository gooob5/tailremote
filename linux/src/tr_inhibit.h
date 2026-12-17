#pragma once

/*
 * Desktop idle/screensaver inhibition over D-Bus, for desktops where the
 * Wayland idle-inhibit protocol is unavailable or ineffective (GNOME, KDE).
 *
 * Tries, in order:
 *   org.gnome.SessionManager.Inhibit (idle + suspend)  - GNOME
 *   org.freedesktop.ScreenSaver.Inhibit                - KDE, others
 * The inhibitor lives as long as the returned handle (D-Bus connection).
 */

typedef struct tr_inhibit tr_inhibit_t;

tr_inhibit_t *tr_inhibit_create(const char *reason);
/* Which API is holding the inhibitor: "gnome-session", "screensaver" or "none". */
const char *tr_inhibit_method(const tr_inhibit_t *h);
void tr_inhibit_destroy(tr_inhibit_t *h);
