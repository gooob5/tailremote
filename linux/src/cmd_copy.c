#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * `tailremote copy [--type MIME]` - put stdin on the desktop clipboard.
 *
 * A wl-copy replacement that also works on GNOME, where wl-copy cannot take
 * the selection without focus. Like wl-copy, the parent returns as soon as
 * the selection is set and a background child keeps serving it until another
 * client takes the clipboard (or 30 minutes pass).
 */

#include "cmd_copy.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "tr_desktop.h"
#include "gnome/tr_mutter.h"

#define TR_COPY_MAX (16u * 1024u * 1024u)

static uint8_t *read_stdin(size_t *len) {
    size_t cap = 4096, used = 0;
    uint8_t *buf = (uint8_t *)malloc(cap);
    while (buf) {
        if (used == cap) {
            if (cap >= TR_COPY_MAX) { free(buf); return NULL; }
            uint8_t *nb = (uint8_t *)realloc(buf, cap * 2);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
            cap *= 2;
        }
        ssize_t n = read(STDIN_FILENO, buf + used, cap - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        used += (size_t)n;
    }
    *len = used;
    return buf;
}

int tr_cmd_copy(int argc, char **argv) {
    const char *mime = "text/plain;charset=utf-8";
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--type") == 0 && i + 1 < argc) mime = argv[++i];
    }
    if (tr_desktop_backend() != TR_DESKTOP_GNOME) {
        char *wl[] = { "wl-copy", "--type", (char *)mime, NULL };
        execvp(wl[0], wl);
        fprintf(stderr, "tailremote copy: wl-copy not found\n");
        return 127;
    }
#ifdef TAILREMOTE_HAS_GNOME
    size_t len = 0;
    uint8_t *data = read_stdin(&len);
    if (!data) return 1;

    int pfd[2];
    if (pipe(pfd) != 0) { free(data); return 1; }
    /* Fork before any thread exists (sd-bus dispatch threads start later). */
    pid_t pid = fork();
    if (pid < 0) { free(data); return 1; }
    if (pid > 0) {
        close(pfd[1]);
        char ok = 0;
        ssize_t n;
        do { n = read(pfd[0], &ok, 1); } while (n < 0 && errno == EINTR);
        close(pfd[0]);
        free(data);
        return (n == 1 && ok == 'y') ? 0 : 1;
    }
    close(pfd[0]);
    setsid();
    tr_mutter_session_t *s = tr_mutter_session_open_input_only();
    bool ok = s && tr_mutter_clipboard_write(s, mime, data, len) == 0;
    free(data);
    ssize_t ign = write(pfd[1], ok ? "y" : "n", 1);
    (void)ign;
    close(pfd[1]);
    if (!ok) _exit(1);
    /* Serve paste requests until another client owns the selection. */
    struct timespec nap = { 0, 200 * 1000 * 1000 };
    usleep(300000); /* let SelectionOwnerChanged(owner=true) arrive */
    for (int i = 0; i < 30 * 60 * 5 && tr_mutter_clipboard_owned(s); i++) nanosleep(&nap, NULL);
    tr_mutter_session_unref(s);
    _exit(0);
#else
    return 1;
#endif
}
