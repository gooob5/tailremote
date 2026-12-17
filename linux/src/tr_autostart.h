#pragma once

/*
 * "Launch at login" for non-Hyprland desktops (Ubuntu GNOME/KDE).
 *
 * When the packaged systemd user unit is installed, login start is owned by
 * systemd (graphical-session.target) and the panel toggle enables/disables
 * that unit. Writing an XDG autostart entry as well would start a second host
 * on port 7442. Hyprland keeps its original XDG-autostart behaviour.
 */

#include <stdbool.h>

#define TR_SYSTEMD_UNIT "tailremote-host.service"

/* systemd user unit present and systemctl available, on a non-Hyprland backend. */
bool tr_autostart_uses_systemd(void);
/* `systemctl --user is-enabled` == enabled. */
bool tr_autostart_systemd_enabled(void);
/* enable/disable (without --now: the running host keeps serving). */
bool tr_autostart_systemd_set(bool enable);

/* Pure helper (unit-tested): parse `systemctl is-enabled` output. */
bool tr_autostart_parse_is_enabled(const char *out);
