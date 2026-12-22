#pragma once

/*
 * GNOME / Mutter backend (Wayland and X11 sessions).
 *
 * Uses Mutter's session-bus APIs, the same ones gnome-remote-desktop uses:
 *   org.gnome.Mutter.RemoteDesktop  - pointer/keyboard injection, clipboard
 *   org.gnome.Mutter.ScreenCast     - PipeWire screen streams, virtual monitors
 *   org.gnome.Mutter.DisplayConfig  - monitor enumeration
 *
 * No portal dialog is involved, so the host can run as a systemd user service
 * and accept a remote viewer without anybody at the machine. Mutter ties every
 * session to our D-Bus connection: if the host crashes, Mutter tears down its
 * streams and virtual monitors automatically.
 */

#include "tr_capture.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct tr_mutter_session tr_mutter_session_t;

enum {
    TR_MUTTER_CURSOR_HIDDEN   = 0,
    TR_MUTTER_CURSOR_EMBEDDED = 1,
    TR_MUTTER_CURSOR_METADATA = 2,
};

/* Mutter RemoteDesktop API reachable on the session bus? Cached briefly. */
bool tr_mutter_available(void);

/* Enumerate monitors via DisplayConfig. Returns count or < 0. Virtual monitors
 * created by tr_mutter_virtual_ensure() are reported with id "TAILREMOTE"-style
 * names and headless = true. */
int tr_mutter_list_displays(tr_display_t *out, int max_out);

/*
 * Open a RemoteDesktop session with a linked ScreenCast stream.
 *   connector != NULL : RecordMonitor(connector)
 *   connector == NULL : RecordVirtual (virtual monitor; size comes from the
 *                       PipeWire consumer's format, see tr_pw_video fixed size)
 * Blocks until the PipeWire node id is known (timeout ~5 s).
 */
tr_mutter_session_t *tr_mutter_session_open(const char *connector, int cursor_mode);

/* Like tr_mutter_session_open, for the window that has focus right now. */
tr_mutter_session_t *tr_mutter_session_open_area(int x, int y, int w, int h, int cursor_mode);
void tr_mutter_session_set_stream_size(tr_mutter_session_t *s, int w, int h);
/* The viewer sees only the part of the stream that starts here: pointer positions count from it. */
void tr_mutter_session_set_origin(tr_mutter_session_t *s, int x, int y);

/* RemoteDesktop session without a screen cast: keyboard / clipboard only. */
tr_mutter_session_t *tr_mutter_session_open_input_only(void);

uint32_t tr_mutter_session_node_id(tr_mutter_session_t *s);
bool     tr_mutter_session_closed(tr_mutter_session_t *s);
/* Stream logical size (for absolute pointer mapping). 0 if unknown. */
void     tr_mutter_session_stream_size(tr_mutter_session_t *s, int *w, int *h);
/* Connector name Mutter assigned (virtual monitors: e.g. "Meta-0"). */
bool     tr_mutter_session_connector(tr_mutter_session_t *s, char *out, size_t cap);

void tr_mutter_session_ref(tr_mutter_session_t *s);
void tr_mutter_session_unref(tr_mutter_session_t *s);
/* End the session now even if others still hold references (see tr_mutter.c). */
void tr_mutter_session_stop(tr_mutter_session_t *s);

/* Input (fire-and-forget, ordered). Coordinates are stream-logical pixels. */
int tr_mutter_pointer_abs(tr_mutter_session_t *s, double x, double y);
int tr_mutter_pointer_rel(tr_mutter_session_t *s, double dx, double dy);
int tr_mutter_pointer_button(tr_mutter_session_t *s, int32_t evdev_button, bool pressed);
int tr_mutter_pointer_axis(tr_mutter_session_t *s, double dx, double dy, uint32_t flags);
int tr_mutter_pointer_axis_discrete(tr_mutter_session_t *s, uint32_t axis, int32_t steps);
int tr_mutter_key_keycode(tr_mutter_session_t *s, uint32_t evdev_keycode, bool pressed);
int tr_mutter_key_keysym(tr_mutter_session_t *s, uint32_t keysym, bool pressed);

/* Clipboard through the RemoteDesktop session (Mutter >= 3.36). */
int tr_mutter_clipboard_enable(tr_mutter_session_t *s);
/* Read selection as mime type. Caller frees *data. */
int tr_mutter_clipboard_read(tr_mutter_session_t *s, const char *mime,
                             uint8_t **data, size_t *len);
/* Offer data as the session's selection. Data is copied. */
int tr_mutter_clipboard_write(tr_mutter_session_t *s, const char *mime,
                              const uint8_t *data, size_t len);
/* True while this session owns the selection (cleared by SelectionOwnerChanged). */
bool tr_mutter_clipboard_owned(tr_mutter_session_t *s);
/* Number of SelectionOwnerChanged signals seen (clipboard must be enabled). */
uint64_t tr_mutter_clipboard_generation(tr_mutter_session_t *s);
/* List mime types of the current selection owner (newline separated). */
int tr_mutter_clipboard_mimes(tr_mutter_session_t *s, char *out, size_t cap);

/* Axis flags for NotifyPointerAxis (Mutter enum). */
enum {
    TR_MUTTER_AXIS_FINISH            = 1 << 0,
    TR_MUTTER_AXIS_SOURCE_WHEEL      = 1 << 1,
    TR_MUTTER_AXIS_SOURCE_FINGER     = 1 << 2,
    TR_MUTTER_AXIS_SOURCE_CONTINUOUS = 1 << 3,
};

/* ---- Session registry: lets input find the session that streams a display. ---- */
void tr_mutter_registry_put(const char *display_id, tr_mutter_session_t *s);
void tr_mutter_registry_drop(const char *display_id, tr_mutter_session_t *s);
/* Returns a new reference or NULL. */
tr_mutter_session_t *tr_mutter_registry_get(const char *display_id);
/* Any live session (for keyboard / clipboard). Returns a new reference or NULL. */
tr_mutter_session_t *tr_mutter_registry_any(void);

/* ---- Virtual (headless) monitors ---- */
/* Create or resize the named virtual monitor. Returns 0 on success. */
int  tr_mutter_virtual_ensure(const char *name, int width, int height, int fps);
int  tr_mutter_virtual_remove(const char *name);
/* Attach a frame sink to the virtual monitor's stream (NULL detaches). */
int  tr_mutter_virtual_set_sink(const char *name, tr_frame_cb cb, void *userdata);
void tr_mutter_virtual_request_settle(const char *name);
bool tr_mutter_virtual_exists(const char *name);
/* Map Mutter connector -> virtual name, if it is ours. */
bool tr_mutter_virtual_name_for_connector(const char *connector, char *out, size_t cap);

/* ---- Real monitors off while a virtual display is the only output ---- */
/* Save the current monitor layout (real monitors only) unless one is saved
 * already; also written to $XDG_STATE_HOME/tailremote/display-layout (0600)
 * so a later host start can restore it after a crash. Call before creating
 * the virtual monitor: Mutter rearranges the real monitors when it appears. */
int  tr_mutter_display_save(void);
/* Make the named virtual monitor the only, primary output at want_scale
 * (closest supported scale). Temporary config: monitors.xml is untouched. */
int  tr_mutter_display_solo(const char *virtual_name, double want_scale);
/* Re-apply the saved layout (exact positions, scale, rotation, modes,
 * primary) once no TailRemote virtual monitor is left, then forget it.
 * Returns 0 if nothing was saved. */
int  tr_mutter_display_restore(void);
bool tr_mutter_display_saved(void);
/* Host start: restore a layout left saved by a host that did not exit cleanly. */
void tr_mutter_display_restore_stale(void);

/* ---- Pure helpers (unit-tested) ---- */
/* Map viewer button index (0=left,1=middle,2=right,3=back,4=forward) to evdev BTN_*. */
int32_t tr_mutter_button_code(uint32_t button_index);
