#include "host/tr_mic.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SOURCE "tailremote_deck_mic"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_fd = -1;
static bool g_on;

static bool fifo_path(char *out, size_t cap) {
    const char *run = getenv("XDG_RUNTIME_DIR");
    return run && snprintf(out, cap, "%s/tailremote-mic.fifo", run) < (int)cap;
}

static void unload(void) {
    if (system("pactl list short modules 2>/dev/null | awk '/source_name=" SOURCE "( |$)/{print $1}' "
               "| xargs -r -n1 pactl unload-module >/dev/null 2>&1") != 0) {}
}

void tr_mic_open(void) {
    /* Off unless TR_DECK_MIC=1: pipewire-pulse segfaulted in module-pipe-tunnel with this source loaded. */
    if (!getenv("TR_DECK_MIC")) return;
    char path[256], cmd[512];
    pthread_mutex_lock(&g_mu);
    if (!g_on && fifo_path(path, sizeof(path))) {
        unload();
        snprintf(cmd, sizeof(cmd),
                 "pactl load-module module-pipe-source source_name=" SOURCE " file=%s format=s16le rate=%d channels=1 "
                 "source_properties=device.description=TailRemote_Deck_Mic >/dev/null 2>&1", path, TR_MIC_RATE);
        if (system(cmd) == 0) {
            g_fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
            /* A small pipe: late audio is dropped, not queued. */
            if (g_fd >= 0) (void)fcntl(g_fd, F_SETPIPE_SZ, 4096);
            g_on = true;
            fprintf(stderr, "[tailremote] mic: source \"TailRemote Deck Mic\" %s\n", g_fd >= 0 ? "ready" : "added, pipe not writable");
        } else {
            fprintf(stderr, "[tailremote] mic: could not add the microphone source (pactl)\n");
        }
    }
    pthread_mutex_unlock(&g_mu);
}

void tr_mic_write(const uint8_t *pcm, size_t len) {
    pthread_mutex_lock(&g_mu);
    if (g_fd >= 0 && len >= 2 && len <= 4096) {
        if (write(g_fd, pcm, len & ~(size_t)1) < 0 && errno == EPIPE) {
            close(g_fd);
            g_fd = -1;
        }
    }
    pthread_mutex_unlock(&g_mu);
}

void tr_mic_close(void) {
    pthread_mutex_lock(&g_mu);
    if (g_fd >= 0) close(g_fd);
    g_fd = -1;
    g_on = false;
    unload();
    pthread_mutex_unlock(&g_mu);
}
