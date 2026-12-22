#pragma once
/*
 * Game streaming shows the game's window only, as Steam Remote Play does:
 * no desktop, notifications or other programs' popups.
 */
#include <stdbool.h>
#include <stdint.h>

/* On for a Steam game session; off for remote desktop. */
void tr_capture_set_game_window(bool on);
bool tr_capture_game_window(void);

/* The focused window, if it is one to stream (a game's, or Steam Big Picture):
 * its X window id, or 1 for a game drawing without XWayland. 0 otherwise. */
uint64_t tr_game_window_focused(void);
/* Whether a Steam game (told by its environment in proc_dir) is among the Wayland server's
 * clients, from the output of `ss -xpH`. */
bool tr_game_window_wayland_in(const char *sockets, const char *proc_dir);
/* While Steam's launch waits on the user, its question is what to show. */
void tr_capture_set_steam_waiting(bool on);
bool tr_capture_steam_waiting(void);
/* Steam's desktop window to show then (focused, or the newest one); 0 if none. */
uint64_t tr_game_window_steam(void);
/* The window's place on the screen; false if unknown. */
bool tr_game_window_rect(uint64_t window, int *x, int *y, int *w, int *h, uint64_t *surface);
/* False once the window has closed or been hidden: its area then shows what was behind it. */
bool tr_game_window_visible(uint64_t window);
/* The same, cheap enough to ask for every frame. */
bool tr_game_window_mapped(uint64_t window);
/* False while the surface is still all black. A new window shows the desktop behind it until the
 * game first draws, so nothing of its area may be streamed before. */
bool tr_game_window_painted(uint64_t surface);
/* Activate the game's X window again (not Big Picture, not a Wayland game). */
void tr_game_window_refocus(uint64_t window);
/* Move the window up or down on the screen. */
void tr_game_window_move_y(uint64_t window, int dy);
/* Ask the window to close, as its close button does. False: it can't be asked. */
bool tr_game_window_close(uint64_t window);
/* The newest window of a game, focused or not; 0 if none. */
uint64_t tr_game_window_find(void);

/* Set once the game itself is on screen (not Steam, not a splash screen): until then the viewer
 * keeps its launching screen. */
void tr_capture_set_game_drawn(bool on);
bool tr_capture_game_drawn(void);
/* A game's own window, or a Wayland game: not Steam's and not a splash screen. */
bool tr_game_window_real(uint64_t window);
/* No notification banners over the game: off while a game streams, the owner's setting back after.
 * A marker file keeps that setting across a host that dies mid-stream. */
void tr_game_banners_off(void);
void tr_game_banners_restore(void);
