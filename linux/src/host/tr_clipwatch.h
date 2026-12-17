#pragma once

/*
 * Host -> viewer clipboard sync. While at least one viewer session is
 * connected, watch the desktop clipboard and push changes over the WebRTC
 * "input" data channel in the same messages the macOS and Windows hosts send:
 *   {"type":"clipboard-text","text":"..."}   text <= 64 KiB
 *   {"type":"clipboard-text","fetch":true}  text <= 2 MiB (viewer GETs /api/clipboard)
 *   {"type":"clipboard-file",...}           a copied file (first of a text/uri-list),
 *                                           served once asked by /api/files/download
 *   {"type":"clipboard-rich"}               other non-text content (images...)
 * Backends with an owner-change signal (GNOME/Mutter, X11/XFixes) are read
 * only after a change; others (portal/wl-paste) are polled once a second.
 * Not started on the original Hyprland backend.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct tr_host tr_host_t;

typedef enum {
    TR_CLIPMSG_NONE = 0,     /* nothing to send (empty / too large / invalid) */
    TR_CLIPMSG_TEXT_INLINE,
    TR_CLIPMSG_TEXT_FETCH,
    TR_CLIPMSG_RICH,
} tr_clipmsg_kind_t;

#define TR_CLIPWATCH_INLINE_MAX (64u * 1024u)
#define TR_CLIPWATCH_TEXT_MAX   (2u * 1024u * 1024u)

/* Pure (unit-tested): what to tell viewers about this clipboard content. */
tr_clipmsg_kind_t tr_clipwatch_classify(const char *mime, const uint8_t *data, size_t len);
/* Pure: FNV-1a over mime + data, for change detection. */
uint64_t tr_clipwatch_hash(const char *mime, const uint8_t *data, size_t len);

/* Pure: first local file path in a text/uri-list ("file:///p" or
 * "file://localhost/p", percent-decoded, absolute, no NUL). Comment lines
 * starting with '#' are skipped. Returns false when there is none. */
bool tr_clipwatch_first_file(const uint8_t *uri_list, size_t len, char *out, size_t cap);

/* Host -> viewer file offer ("clipboard-file"): the download token table.
 * Tokens are 128-bit random hex; the 8 most recent offers stay valid.
 * Returns false for unknown tokens or files that are no longer regular. */
bool tr_clipwatch_register_download(const char *path, char *token_out, size_t cap);
bool tr_clipwatch_lookup_download(const char *token, char *path, size_t path_cap,
                                  char *name, size_t name_cap);

/* Writes the host makes itself (viewer paste, upload to clipboard) are not
 * echoed back: tr_clipboard_write records them, the watcher absorbs a change
 * whose content matches one of the last few. */
void tr_clipwatch_note_host_write(const uint8_t *data, size_t len);
bool tr_clipwatch_is_host_write(const uint8_t *data, size_t len);

void tr_clipwatch_start(tr_host_t *host);
void tr_clipwatch_stop(void);
