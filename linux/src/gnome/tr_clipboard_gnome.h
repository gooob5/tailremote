#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Same contract as tr_clipboard_read / tr_clipboard_write (tr_input.h). */
int  tr_clipboard_gnome_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int  tr_clipboard_gnome_write(const char *mime, const uint8_t *data, size_t len);
void tr_clipboard_gnome_shutdown(void);
/* Changes whenever the clipboard owner changes; false if unavailable. */
bool tr_clipboard_gnome_change_generation(uint64_t *out);

/* Pick the best MIME type from a newline-separated offer list (unit-tested). */
const char *tr_clipboard_pick_mime(const char *offered, const char *hint);
