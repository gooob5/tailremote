#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Same contract as tr_clipboard_read / tr_clipboard_write (tr_input.h). */
int  tr_clipboard_x11_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out);
int  tr_clipboard_x11_write(const char *mime, const uint8_t *data, size_t len);
void tr_clipboard_x11_shutdown(void);
/* True while this process owns CLIPBOARD (cleared on SelectionClear). */
bool tr_clipboard_x11_owned(void);
/* Counter bumped on every CLIPBOARD owner change (XFixes); false if unavailable. */
bool tr_clipboard_x11_change_generation(uint64_t *out);
