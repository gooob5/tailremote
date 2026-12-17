#pragma once

/*
 * xdg-desktop-portal RemoteDesktop + ScreenCast client (used on KDE Plasma
 * Wayland, where KWin offers neither wlroots protocols nor Mutter's D-Bus
 * API to unprivileged clients).
 *
 * Consent: the first session shows the desktop's portal dialog on the host
 * screen. The session is requested with persist_mode=2; the restore token
 * the portal returns is stored in $XDG_CONFIG_HOME/tailremote/portal-restore-token
 * (mode 0600) so later sessions start without a dialog until the user revokes
 * the permission in the desktop settings.
 *
 * One process-wide session covers the monitors the user selected.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TR_PORTAL_MAX_STREAMS 8

typedef struct {
    char     id[32];    /* "PORTAL-<n>" in the portal's stream order */
    uint32_t node_id;   /* PipeWire node */
    int      x, y, width, height;
} tr_portal_stream_t;

/* RemoteDesktop >= v2 and ScreenCast are on the session bus. */
bool tr_portal_available(void);

/* Open (or restore) the session. cursor_embedded selects the cursor mode;
 * a change reopens the session (silently when a restore token exists).
 * timeout_ms bounds the wait for user consent. Returns 0 on success. */
int  tr_portal_ensure(bool cursor_embedded, int timeout_ms);
/* Start opening the session in the background if none is open or opening
 * (consent may take minutes). */
void tr_portal_request_async(void);
/* Wait up to timeout_ms for a pending open; true when a session is alive. */
bool tr_portal_wait_alive(int timeout_ms);
/* An open (possibly waiting for consent) is in progress. */
bool tr_portal_pending(void);
/* Copy the session's streams; returns count (0 when no session). */
int  tr_portal_streams(tr_portal_stream_t *out, int max_out);
/* Stream by id ("" / NULL = first). */
bool tr_portal_find_stream(const char *id, tr_portal_stream_t *out);
/* New PipeWire remote fd for the session (caller owns it), -1 on error. */
int  tr_portal_open_pipewire_remote(void);
/* Session alive (not closed by the compositor/user). */
bool tr_portal_session_alive(void);
/* Generation counter: increments every time a new session starts. */
unsigned tr_portal_generation(void);
void tr_portal_close(void);

/* Input (no-ops returning -1 without a session). Buttons are evdev BTN_*. */
int tr_portal_pointer_abs(uint32_t node_id, double x, double y);
int tr_portal_pointer_button(int32_t evdev_button, bool down);
int tr_portal_pointer_axis(double dx, double dy);
int tr_portal_pointer_motion(double dx, double dy);
int tr_portal_key_keycode(int32_t evdev_key, bool down);
int tr_portal_key_keysym(int32_t keysym, bool down);

/* Pure helpers (unit-tested). */
/* Request object path for a D-Bus unique name (":1.42") and handle token. */
bool tr_portal_request_path(const char *unique_name, const char *token, char *out, size_t cap);
/* Restore token must be a short printable string. */
bool tr_portal_token_valid(const char *tok);
