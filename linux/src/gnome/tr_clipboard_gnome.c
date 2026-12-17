#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * GNOME clipboard via the Mutter RemoteDesktop session.
 *
 * wl-clipboard cannot own or read the selection on Mutter without keyboard
 * focus (no data-control protocol), so on GNOME the host uses a long-lived
 * input-only RemoteDesktop session that it keeps for the process lifetime:
 * the selection it sets stays valid after the HTTP request returns.
 */

#include "gnome/tr_clipboard_gnome.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gnome/tr_mutter.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_mutter_session_t *g_clip;

static tr_mutter_session_t *clip_session(void) {
    pthread_mutex_lock(&g_mu);
    if (g_clip && tr_mutter_session_closed(g_clip)) {
        tr_mutter_session_unref(g_clip);
        g_clip = NULL;
    }
    if (!g_clip) g_clip = tr_mutter_session_open_input_only();
    tr_mutter_session_t *s = g_clip;
    if (s) tr_mutter_session_ref(s);
    pthread_mutex_unlock(&g_mu);
    return s;
}

static bool list_has(const char *list, const char *want) {
    size_t n = strlen(want);
    const char *p = list;
    while (p && *p) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == n && strncmp(p, want, n) == 0) return true;
        p = e ? e + 1 : NULL;
    }
    return false;
}

const char *tr_clipboard_pick_mime(const char *offered, const char *hint) {
    if (!offered) return NULL;
    if (hint && hint[0] && list_has(offered, hint)) return hint;
    static const char *order[] = {
        "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", "STRING", "TEXT", "image/png", NULL,
    };
    for (int i = 0; order[i]; i++) {
        if (list_has(offered, order[i])) return order[i];
    }
    return NULL;
}

int tr_clipboard_gnome_read(char *mime_out, size_t mime_cap, uint8_t **data_out, size_t *len_out) {
    tr_mutter_session_t *s = clip_session();
    if (!s) return -1;
    char offered[1024] = "";
    tr_mutter_clipboard_mimes(s, offered, sizeof(offered));
    const char *mime = tr_clipboard_pick_mime(offered, mime_out);
    char chosen[128];
    snprintf(chosen, sizeof(chosen), "%s", mime ? mime : "text/plain;charset=utf-8");
    int rc = tr_mutter_clipboard_read(s, chosen, data_out, len_out);
    tr_mutter_session_unref(s);
    if (rc == 0 && mime_out && mime_cap) {
        bool text = strncmp(chosen, "text/", 5) == 0 || strcmp(chosen, "UTF8_STRING") == 0 ||
                    strcmp(chosen, "STRING") == 0 || strcmp(chosen, "TEXT") == 0;
        snprintf(mime_out, mime_cap, "%s",
                 text && strcmp(chosen, "text/html") != 0 ? "text/plain;charset=utf-8" : chosen);
    }
    return rc;
}

int tr_clipboard_gnome_write(const char *mime, const uint8_t *data, size_t len) {
    tr_mutter_session_t *s = clip_session();
    if (!s) return -1;
    int rc = tr_mutter_clipboard_write(s, mime && mime[0] ? mime : "text/plain;charset=utf-8", data, len);
    tr_mutter_session_unref(s);
    return rc;
}

void tr_clipboard_gnome_shutdown(void) {
    pthread_mutex_lock(&g_mu);
    tr_mutter_session_unref(g_clip);
    g_clip = NULL;
    pthread_mutex_unlock(&g_mu);
}
