#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * xdg-desktop-portal capture backend (KDE Plasma Wayland and other desktops
 * whose portal implements RemoteDesktop + ScreenCast): one portal session
 * (tr_portal) provides a PipeWire node per monitor; each tr_capture consumes
 * its monitor's node through a PipeWire remote fd from OpenPipeWireRemote.
 *
 * A supervisor thread re-opens the stream when the session is replaced
 * (cursor mode change), closed by the desktop, or PipeWire drops the node.
 */

#include "capture/tr_capture_alt.h"
#include "tr_desktop.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_GNOME /* sd-bus + PipeWire */
#include "capture/tr_pw_video.h"
#include "portal/tr_portal.h"

typedef struct {
    char        display_id[64];
    int         fps;
    tr_frame_cb on_frame;
    void       *userdata;

    pthread_mutex_t mu;
    pthread_cond_t  cv;
    pthread_t       thread;
    bool            started;
    bool            stop;
    atomic_bool     show_cursor;
    atomic_bool     reopen;

    unsigned        gen;    /* portal session generation of the open stream */
    tr_pw_video_t  *video;  /* guarded by mu for settle */
} pcap_t;

static void close_stream(pcap_t *p) {
    pthread_mutex_lock(&p->mu);
    tr_pw_video_t *v = p->video;
    p->video = NULL;
    pthread_mutex_unlock(&p->mu);
    if (v) tr_pw_video_destroy(v);
}

static bool open_stream(pcap_t *p) {
    /* Blocks while the consent dialog is up (bounded); the supervisor retries. */
    if (tr_portal_ensure(atomic_load(&p->show_cursor), 120000) != 0) return false;
    tr_portal_stream_t st;
    if (!tr_portal_find_stream(p->display_id, &st)) {
        fprintf(stderr, "[tailremote] portal capture: display '%s' not in the shared monitors\n", p->display_id);
        return false;
    }
    int fd = tr_portal_open_pipewire_remote();
    if (fd < 0) return false;
    tr_pw_video_cfg_t cfg = { .node_id = st.node_id, .pw_fd = fd, .target_fps = p->fps };
    tr_pw_video_t *v = tr_pw_video_create(&cfg); /* takes fd */
    if (!v) return false;
    tr_pw_video_set_sink(v, p->on_frame, p->userdata);
    pthread_mutex_lock(&p->mu);
    p->video = v;
    p->gen = tr_portal_generation();
    pthread_mutex_unlock(&p->mu);
    return true;
}

static bool stream_broken(pcap_t *p) {
    if (!tr_portal_session_alive()) return true;
    pthread_mutex_lock(&p->mu);
    bool bad = !p->video || tr_pw_video_failed(p->video) || p->gen != tr_portal_generation();
    pthread_mutex_unlock(&p->mu);
    return bad;
}

static void *supervisor_main(void *arg) {
    pcap_t *p = (pcap_t *)arg;
    int backoff_ms = 250;
    bool opened = open_stream(p);
    pthread_mutex_lock(&p->mu);
    while (!p->stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int wait_ms = opened ? 300 : backoff_ms;
        ts.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
        ts.tv_sec += wait_ms / 1000 + ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&p->cv, &p->mu, &ts);
        if (p->stop) break;
        pthread_mutex_unlock(&p->mu);

        bool want_reopen = atomic_exchange(&p->reopen, false);
        if (opened && (want_reopen || stream_broken(p))) {
            if (!want_reopen) {
                fprintf(stderr, "[tailremote] portal capture: stream for %s lost, reopening\n",
                        p->display_id[0] ? p->display_id : "primary");
            }
            close_stream(p);
            opened = false;
            backoff_ms = want_reopen ? 0 : 250;
        }
        if (!opened) {
            opened = open_stream(p);
            if (opened) backoff_ms = 250;
            else if (backoff_ms < 4000) backoff_ms = backoff_ms ? backoff_ms * 2 : 250;
        }
        pthread_mutex_lock(&p->mu);
    }
    pthread_mutex_unlock(&p->mu);
    close_stream(p);
    return NULL;
}

static void *pcap_create(const char *display_id, int fps, tr_frame_cb cb, void *ud) {
    pcap_t *p = (pcap_t *)calloc(1, sizeof(*p));
    if (!p) return NULL;
    if (display_id) snprintf(p->display_id, sizeof(p->display_id), "%s", display_id);
    p->fps = fps > 0 ? fps : 60;
    p->on_frame = cb;
    p->userdata = ud;
    pthread_mutex_init(&p->mu, NULL);
    pthread_cond_init(&p->cv, NULL);
    atomic_init(&p->show_cursor, false);
    atomic_init(&p->reopen, false);
    return p;
}

static int pcap_start(void *impl) {
    pcap_t *p = (pcap_t *)impl;
    if (!p || p->started) return -1;
    p->stop = false;
    if (pthread_create(&p->thread, NULL, supervisor_main, p) != 0) return -1;
    p->started = true;
    return 0;
}

static void pcap_stop(void *impl) {
    pcap_t *p = (pcap_t *)impl;
    if (!p || !p->started) return;
    pthread_mutex_lock(&p->mu);
    p->stop = true;
    pthread_cond_broadcast(&p->cv);
    pthread_mutex_unlock(&p->mu);
    pthread_join(p->thread, NULL);
    p->started = false;
}

static void pcap_set_show_cursor(void *impl, bool show) {
    pcap_t *p = (pcap_t *)impl;
    if (!p) return;
    bool old = atomic_exchange(&p->show_cursor, show);
    if (old != show && p->started) {
        atomic_store(&p->reopen, true);
        pthread_mutex_lock(&p->mu);
        pthread_cond_broadcast(&p->cv);
        pthread_mutex_unlock(&p->mu);
    }
}

static void pcap_request_settle(void *impl) {
    pcap_t *p = (pcap_t *)impl;
    if (!p) return;
    pthread_mutex_lock(&p->mu);
    if (p->video) tr_pw_video_request_settle(p->video);
    pthread_mutex_unlock(&p->mu);
}

static bool pcap_get_stats(void *impl, tr_capture_stats_t *out) {
    pcap_t *p = (pcap_t *)impl;
    bool ok = false;
    if (!p) return false;
    pthread_mutex_lock(&p->mu);
    if (p->video) ok = tr_pw_video_get_stats(p->video, out);
    pthread_mutex_unlock(&p->mu);
    return ok;
}

static void pcap_destroy(void *impl) {
    pcap_t *p = (pcap_t *)impl;
    if (!p) return;
    pcap_stop(p);
    pthread_cond_destroy(&p->cv);
    pthread_mutex_destroy(&p->mu);
    free(p);
}

static const tr_capture_alt_ops_t k_portal_capture = {
    .name = "portal",
    .create = pcap_create,
    .start = pcap_start,
    .stop = pcap_stop,
    .set_show_cursor = pcap_set_show_cursor,
    .request_settle = pcap_request_settle,
    .get_stats = pcap_get_stats,
    .destroy = pcap_destroy,
};

/* ---------------- displays ---------------- */

/* Monitors are known only once the user (or a stored restore token) has
 * granted a session. Until then the list is empty and opening is started in
 * the background, so status requests never block on the consent dialog. */
static int pdisp_list(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return -1;
    tr_portal_stream_t st[TR_PORTAL_MAX_STREAMS];
    int n = tr_portal_streams(st, TR_PORTAL_MAX_STREAMS);
    if (n == 0) {
        tr_portal_request_async();
        if (tr_portal_wait_alive(1500)) n = tr_portal_streams(st, TR_PORTAL_MAX_STREAMS);
    }
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++) {
        tr_display_t *d = &out[i];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "%s", st[i].id);
        snprintf(d->name, sizeof(d->name), "Screen %d", i + 1);
        d->x = st[i].x;
        d->y = st[i].y;
        d->width = st[i].width;
        d->height = st[i].height;
        d->refresh_hz = 60;
        d->scale = 1.0f;
        d->primary = i == 0;
    }
    return n;
}

static int pdisp_ensure_headless(int w, int h, int fps, float scale, char *out_name, size_t cap) {
    (void)w; (void)h; (void)fps; (void)scale; (void)out_name; (void)cap;
    return -1; /* the portal RemoteDesktop API cannot add monitors */
}

static int pdisp_remove_headless(const char *name) {
    (void)name;
    return -1;
}

static void pdisp_wake_dpms(void) {
    /* Any input is user activity: KWin turns the outputs back on. */
    if (tr_portal_session_alive()) {
        tr_portal_pointer_motion(1, 0);
        tr_portal_pointer_motion(-1, 0);
    }
}

static const tr_display_alt_ops_t k_portal_display = {
    .list_displays = pdisp_list,
    .ensure_headless = pdisp_ensure_headless,
    .remove_headless = pdisp_remove_headless,
    .wake_dpms = pdisp_wake_dpms,
};

const tr_capture_alt_ops_t *tr_capture_portal_ops(void) { return &k_portal_capture; }
const tr_display_alt_ops_t *tr_display_portal_ops(void) { return &k_portal_display; }

#else

const tr_capture_alt_ops_t *tr_capture_portal_ops(void) { return NULL; }
const tr_display_alt_ops_t *tr_display_portal_ops(void) { return NULL; }

#endif
