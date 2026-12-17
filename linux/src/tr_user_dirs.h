#pragma once

/*
 * xdg-user-dirs support: resolve XDG_DOWNLOAD_DIR / XDG_DESKTOP_DIR from
 * $XDG_CONFIG_HOME/user-dirs.dirs, so localized folders (e.g.
 * ~/Téléchargements on a French install) are used instead of ~/Downloads.
 */

#include <stdbool.h>
#include <stddef.h>

/* Pure parser for the user-dirs.dirs format (unit-tested). Looks up `key`
 * (e.g. "XDG_DOWNLOAD_DIR") in `content`; values are "$HOME/..." or
 * "/absolute". Returns true and writes an absolute path to out. A value
 * equal to $HOME itself (xdg-user-dirs' way of disabling a dir) is rejected. */
bool tr_user_dirs_parse(const char *content, const char *key, const char *home, char *out, size_t cap);

/* Reads $XDG_CONFIG_HOME/user-dirs.dirs (or ~/.config/user-dirs.dirs). */
bool tr_user_dirs_lookup(const char *key, char *out, size_t cap);
