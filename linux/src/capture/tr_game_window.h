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
 * its X window id, or 1 for a game drawing without XWayland. 0 otherwise.
 * current is the id being streamed. */
uint64_t tr_game_window_focused(uint64_t current);
/* Activate the game's X window again (not Big Picture, not a Wayland game). */
void tr_game_window_refocus(uint64_t window);
/* The newest window of a game, focused or not; 0 if none. */
uint64_t tr_game_window_find(void);
