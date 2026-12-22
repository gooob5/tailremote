#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * GNOME capture backend: Mutter ScreenCast stream -> PipeWire -> tr_frame_t.
 *
 * A supervisor thread owns the Mutter session. It (re)opens the stream when
 * the cursor mode changes or when Mutter/PipeWire drop it (monitor unplugged,
 * mode change, session lock transitions, PipeWire restart), so a viewer keeps
 * streaming across those events without reconnecting.
 */

#include "capture/tr_game_window.h"
#include "capture/tr_capture_alt.h"
#include "tr_desktop.h"
#include "tr_proc.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef TAILREMOTE_HAS_GNOME
#include <systemd/sd-bus.h>
#include <sys/wait.h>

/* ~/.config/tailremote/hooks/displays-off and displays-on run when the real monitors
 * go dark for a stream and come back (for example to switch room lights). */
static void tr_run_hook(const char *name) {
    const char *home = getenv("HOME");
    char p[600];
    if (!home) return;
    snprintf(p, sizeof(p), "%s/.config/tailremote/hooks/%s", home, name);
    if (access(p, X_OK) != 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        if (fork() == 0) { tr_proc_close_fds_from(3); execl(p, p, (char *)NULL); _exit(127); }
        _exit(0);
    }
    if (pid > 0) waitpid(pid, NULL, 0);
    fprintf(stderr, "[tailremote] gnome: ran hook %s\n", name);
}
#include "capture/tr_pw_video.h"
#include "gnome/tr_mutter.h"
#include "tr_settings.h"

typedef struct {
    char        display_id[64];
    char        connector[64];
    int         fps;
    tr_frame_cb on_frame;
    void       *userdata;
    bool        is_virtual;

    pthread_mutex_t mu;
    pthread_cond_t  cv;
    pthread_t       thread;
    bool            started;
    bool            stop;
    atomic_bool     show_cursor;
    atomic_bool     reopen;

    tr_mutter_session_t *sess;   /* supervisor thread only */

    uint64_t window; /* supervisor thread only: the game window streamed, 0 = a monitor */
    uint64_t area_window; /* the window the area stream shows */
    char     cut_from[64]; /* supervisor thread only: the monitor the window is cut out of, "" = an area stream */
    tr_pw_video_t       *video;  /* guarded by mu for settle */
} gcap_t;

static int resolve_connector(const char *display_id, char *out, size_t cap) {
    tr_display_t d[16];
    int n = tr_mutter_list_displays(d, 16);
    if (n <= 0) return -1;
    for (int i = 0; i < n; i++) {
        if (display_id && display_id[0] && strcmp(d[i].id, display_id) == 0) {
            snprintf(out, cap, "%s", d[i].id);
            return 0;
        }
    }
    if (display_id && display_id[0]) return -1;
    for (int i = 0; i < n; i++) {
        if (d[i].primary && !d[i].headless) {
            snprintf(out, cap, "%s", d[i].id);
            return 0;
        }
    }
    snprintf(out, cap, "%s", d[0].id);
    return 0;
}

static void close_stream(gcap_t *g) {
    pthread_mutex_lock(&g->mu);
    tr_pw_video_t *v = g->video;
    g->video = NULL;
    pthread_mutex_unlock(&g->mu);
    if (v) tr_pw_video_destroy(v);
    if (g->sess) {
        tr_mutter_registry_drop(g->display_id[0] ? g->display_id : g->connector, g->sess);
        tr_mutter_session_unref(g->sess);
        g->sess = NULL;
    }
}

static bool open_stream(gcap_t *g) {
    if (g->is_virtual) {
        return tr_mutter_virtual_set_sink(g->display_id, g->on_frame, g->userdata) == 0;
    }
    if (resolve_connector(g->display_id, g->connector, sizeof(g->connector)) != 0) {
        fprintf(stderr, "[tailremote] gnome capture: display '%s' not found\n", g->display_id);
        return false;
    }
    int mode = atomic_load(&g->show_cursor) ? TR_MUTTER_CURSOR_EMBEDDED : TR_MUTTER_CURSOR_HIDDEN;
    tr_mutter_session_t *s = tr_mutter_session_open(g->connector, mode);
    if (!s) return false;
    tr_pw_video_cfg_t cfg = {
        .node_id = tr_mutter_session_node_id(s),
        .pw_fd = -1,
        .target_fps = g->fps,
        .constant_rate = tr_capture_game_window(), /* a still game screen keeps its frame rate */
    };
    tr_pw_video_t *v = tr_pw_video_create(&cfg);
    if (!v) {
        tr_mutter_session_unref(s);
        return false;
    }
    g->sess = s;
    tr_mutter_registry_put(g->display_id[0] ? g->display_id : g->connector, s);
    tr_pw_video_set_sink(v, g->on_frame, g->userdata);
    pthread_mutex_lock(&g->mu);
    g->video = v;
    pthread_mutex_unlock(&g->mu);
    return true;
}

/* The area shows what is behind the window the moment it closes: drop those frames. */
static void area_frame(const tr_frame_t *f, void *ud) {
    gcap_t *g = (gcap_t *)ud;
    if (g->on_frame && tr_game_window_mapped(g->area_window)) g->on_frame(f, g->userdata);
}

/* The monitor that shows all of this area, unscaled; its pixels are then the stream's. */
static bool monitor_of(int x, int y, int w, int h, tr_display_t *out) {
    tr_display_t d[16];
    int n = tr_mutter_list_displays(d, 16);
    for (int i = 0; i < n; i++) {
        if (!d[i].headless && fabsf(d[i].scale - 1.0f) < 0.001f && x >= d[i].x && y >= d[i].y &&
            x + w <= d[i].x + d[i].width && y + h <= d[i].y + d[i].height) {
            *out = d[i];
            return true;
        }
    }
    return false;
}

/* Record the part of the screen the window covers: the window alone, without Mutter's RecordWindow,
 * which crashes GNOME Shell on games. Cut out of its monitor's stream where possible: Mutter limits an
 * area stream to 60 pictures a second, and on a 180 Hz screen every other one then misses its refresh
 * (50 a second from a 60 fps game). The previous stream stays until the new one is up. */
static bool open_area(gcap_t *g, int x, int y, int w, int h) {
    int mode = atomic_load(&g->show_cursor) ? TR_MUTTER_CURSOR_EMBEDDED : TR_MUTTER_CURSOR_HIDDEN;
    tr_display_t mon;
    const bool cut = monitor_of(x, y, w, h, &mon);
    if (cut && g->sess && g->video && !strcmp(g->cut_from, mon.id) && g->area_window == g->window) {
        tr_pw_video_set_crop(g->video, x - mon.x, y - mon.y, w, h); /* it only moved or changed size */
        tr_mutter_session_set_origin(g->sess, x - mon.x, y - mon.y);
        fprintf(stderr, "[tailremote] capture: streaming window 0x%llx, %dx%d at %d,%d\n",
                (unsigned long long)g->window, w, h, x, y);
        return true;
    }
    tr_mutter_session_t *s = cut ? tr_mutter_session_open(mon.id, mode) : tr_mutter_session_open_area(x, y, w, h, mode);
    if (!s) return false;
    if (cut) tr_mutter_session_set_origin(s, x - mon.x, y - mon.y);
    tr_pw_video_cfg_t cfg = { .node_id = tr_mutter_session_node_id(s), .pw_fd = -1, .target_fps = g->fps,
                              .constant_rate = true };
    tr_pw_video_t *v = tr_pw_video_create(&cfg);
    if (!v) {
        tr_mutter_session_unref(s);
        return false;
    }
    if (cut) tr_pw_video_set_crop(v, x - mon.x, y - mon.y, w, h);
    close_stream(g);
    snprintf(g->cut_from, sizeof(g->cut_from), "%s", cut ? mon.id : "");
    g->sess = s;
    g->area_window = g->window;
    tr_mutter_registry_put(g->display_id[0] ? g->display_id : g->connector, s);
    tr_pw_video_set_sink(v, area_frame, g);
    pthread_mutex_lock(&g->mu);
    g->video = v;
    pthread_mutex_unlock(&g->mu);
    fprintf(stderr, "[tailremote] capture: streaming window 0x%llx, %dx%d at %d,%d%s%s\n",
            (unsigned long long)g->window, w, h, x, y, cut ? " of " : "", cut ? mon.id : "");
    return true;
}

static bool stream_broken(gcap_t *g) {
    if (g->is_virtual) return !tr_mutter_virtual_exists(g->display_id);
    if (!g->sess) return true;
    if (tr_mutter_session_closed(g->sess)) return true;
    pthread_mutex_lock(&g->mu);
    bool bad = !g->video || tr_pw_video_failed(g->video);
    pthread_mutex_unlock(&g->mu);
    return bad;
}

/* While Steam or the game is not in front the viewer still needs video, or it gives up: send black. */
static void send_black(gcap_t *g) {
    enum { W = 1280, H = 800 };
    static uint8_t black[W * H * 4];
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    tr_frame_t f = { .width = W, .height = H, .stride = W * 4, .drm_format = 0x34325258u /* XR24 */,
                     .dmabuf_fd = -1, .shm_data = black, .shm_size = sizeof(black),
                     .pts_us = (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000 };
    if (g->on_frame) g->on_frame(&f, g->userdata);
}

static void *supervisor_main(void *arg) {
    gcap_t *g = (gcap_t *)arg;
    int backoff_ms = 250;
    bool opened = !tr_capture_game_window() && open_stream(g);
    int shown[4] = {0, 0, 0, 0};
    uint64_t drawn = 0, pending = 0;
    time_t pending_since = 0;
    uint64_t moved_win = 0;
    int moves = 0;
    uint64_t unreadable = 0; /* a window shown without ever seeing it draw: not waited for as long again */
    pthread_mutex_lock(&g->mu);
    while (!g->stop) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        const bool gated = !g->is_virtual && tr_capture_game_window(); /* window streams look often */
        int wait_ms = opened ? (gated ? 100 : 300) : gated ? 33 : backoff_ms;
        ts.tv_nsec += (long)(wait_ms % 1000) * 1000000L;
        ts.tv_sec += wait_ms / 1000 + ts.tv_nsec / 1000000000L;
        ts.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&g->cv, &g->mu, &ts);
        if (g->stop) break;
        pthread_mutex_unlock(&g->mu);

        bool want_reopen = atomic_exchange(&g->reopen, false);
        if (!g->is_virtual && tr_capture_game_window()) tr_game_banners_off();
        if (!g->is_virtual && tr_capture_game_window()) {
            /* Only the window of Steam's question, the game or Big Picture; black otherwise, so the
             * desktop never shows. The area follows the window when it moves or changes size. */
            if (opened && (want_reopen || stream_broken(g))) {
                close_stream(g);
                opened = false;
                memset(shown, 0, sizeof(shown));
            }
            if (opened && !tr_game_window_visible(g->window)) {
                close_stream(g); /* a splash screen or the game closed: not what was behind it */
                opened = false;
                drawn = pending = 0; /* back full screen, it has to draw again */
                memset(shown, 0, sizeof(shown));
            }
            uint64_t win = tr_game_window_focused();
            if (!win && tr_capture_steam_waiting()) win = tr_game_window_steam();
            if (win && !tr_game_window_visible(win)) win = 0;
            if (win) {
                g->window = win;
                int r[4] = {0, 0, 0, 0};
                uint64_t surface = 0;
                bool area = tr_game_window_rect(win, &r[0], &r[1], &r[2], &r[3], &surface);
                /* GNOME puts urgent notifications at the top of the screen even with banners off, and they stay:
                 * a small game window goes below them. Not for ever, should the game insist on its place. */
                tr_display_t mon;
                if (win != moved_win) {
                    moved_win = win;
                    moves = 0;
                }
                if (area && moves < 3 && !tr_capture_steam_waiting() && tr_game_window_real(win) &&
                    monitor_of(r[0], r[1], r[2], r[3], &mon) && r[1] - mon.y < 160 && (mon.height - r[3]) / 2 >= 160) {
                    tr_game_window_move_y(win, mon.y + (mon.height - r[3]) / 2 - r[1]);
                    moves++;
                    fprintf(stderr, "[tailremote] capture: moved the game window down, clear of notifications\n");
                }
                /* A window that changed size (a game going full screen) has to draw again, or what lies
                 * behind it shows. */
                if (area && opened && surface == drawn && shown[2] > 0 && (r[2] != shown[2] || r[3] != shown[3])) {
                    drawn = pending = 0;
                }
                /* Black until the window has drawn (45 s at most, in case its pixels stay unreadable). */
                if (area && !tr_capture_steam_waiting() && surface != drawn) {
                    if (surface != pending) {
                        pending = surface;
                        pending_since = time(NULL);
                    }
                    const bool painted = tr_game_window_painted(surface);
                    if (painted || time(NULL) - pending_since >= (surface == unreadable ? 5 : 45)) {
                        unreadable = painted ? 0 : surface;
                        drawn = surface;
                    } else {
                        if (opened) {
                            close_stream(g);
                            opened = false;
                            memset(shown, 0, sizeof(shown));
                        }
                        area = false;
                        r[2] = -1; /* not the monitor either */
                    }
                }
                if (area && (!opened || memcmp(r, shown, sizeof(r)) != 0)) {
                    if (open_area(g, r[0], r[1], r[2], r[3])) {
                        opened = true;
                        memcpy(shown, r, sizeof(r));
                    }
                } else if (!area && !opened && r[2] == 0) {
                    opened = open_stream(g); /* a game drawing without XWayland: the monitor */
                }
                if (tr_capture_steam_waiting()) tr_game_window_refocus(win);
            } else {
                /* Something else took the game's focus (a popup): give it back, or the game stalls. */
                uint64_t game = tr_game_window_find();
                if (game) {
                    tr_game_window_refocus(game);
                } else if (opened) {
                    close_stream(g); /* the game has gone: not the desktop */
                    opened = false;
                    g->window = 0;
                    memset(shown, 0, sizeof(shown));
                }
            }
            if (opened && win && !tr_capture_game_drawn() && !tr_capture_steam_waiting() && tr_game_window_real(win)) {
                tr_capture_set_game_drawn(true);
            }
            if (opened && g->video) {
                int w = 0, h = 0;
                tr_pw_video_get_size(g->video, &w, &h);
                tr_mutter_session_set_stream_size(g->sess, w, h);
            }
            if (!opened) send_black(g);
            pthread_mutex_lock(&g->mu);
            continue;
        }
        if (opened && g->window) {
            want_reopen = true; /* back to remote desktop */
            g->window = 0;
        }
        if (opened && (want_reopen || stream_broken(g))) {
            if (!want_reopen) {
                fprintf(stderr, "[tailremote] gnome capture: stream for %s lost, reopening\n",
                        g->display_id[0] ? g->display_id : "primary");
            }
            if (g->is_virtual) tr_mutter_virtual_set_sink(g->display_id, NULL, NULL);
            close_stream(g);
            opened = false;
            backoff_ms = want_reopen ? 0 : 250;
        }
        if (!opened) {
            opened = open_stream(g);
            if (opened) backoff_ms = 250;
            else if (backoff_ms < 4000) backoff_ms = backoff_ms ? backoff_ms * 2 : 250;
        }
        pthread_mutex_lock(&g->mu);
    }
    pthread_mutex_unlock(&g->mu);
    if (g->is_virtual) tr_mutter_virtual_set_sink(g->display_id, NULL, NULL);
    close_stream(g);
    tr_game_banners_restore();
    return NULL;
}

static void *gcap_create(const char *display_id, int fps, tr_frame_cb cb, void *ud) {
    gcap_t *g = (gcap_t *)calloc(1, sizeof(*g));
    if (!g) return NULL;
    if (display_id) snprintf(g->display_id, sizeof(g->display_id), "%s", display_id);
    g->fps = fps > 0 ? fps : 60;
    g->on_frame = cb;
    g->userdata = ud;
    pthread_mutex_init(&g->mu, NULL);
    pthread_cond_init(&g->cv, NULL);
    atomic_init(&g->show_cursor, false);
    atomic_init(&g->reopen, false);
    return g;
}

static int gcap_start(void *impl) {
    gcap_t *g = (gcap_t *)impl;
    if (!g || g->started) return -1;
    g->is_virtual = g->display_id[0] && tr_mutter_virtual_exists(g->display_id);
    if (!g->is_virtual) {
        /* Fail fast (offer returns an error) when the monitor cannot be cast. */
        char conn[64];
        if (resolve_connector(g->display_id, conn, sizeof(conn)) != 0) return -1;
    }
    g->stop = false;
    if (pthread_create(&g->thread, NULL, supervisor_main, g) != 0) return -1;
    g->started = true;
    return 0;
}

static void gcap_stop(void *impl) {
    gcap_t *g = (gcap_t *)impl;
    if (!g || !g->started) return;
    pthread_mutex_lock(&g->mu);
    g->stop = true;
    pthread_cond_broadcast(&g->cv);
    pthread_mutex_unlock(&g->mu);
    pthread_join(g->thread, NULL);
    g->started = false;
}

static void gcap_set_show_cursor(void *impl, bool show) {
    gcap_t *g = (gcap_t *)impl;
    if (!g) return;
    bool old = atomic_exchange(&g->show_cursor, show);
    if (old != show && g->started && !g->is_virtual) {
        atomic_store(&g->reopen, true);
        pthread_mutex_lock(&g->mu);
        pthread_cond_broadcast(&g->cv);
        pthread_mutex_unlock(&g->mu);
    }
}

static void gcap_request_settle(void *impl) {
    gcap_t *g = (gcap_t *)impl;
    if (!g) return;
    if (g->is_virtual) {
        tr_mutter_virtual_request_settle(g->display_id);
        return;
    }
    pthread_mutex_lock(&g->mu);
    if (g->video) tr_pw_video_request_settle(g->video);
    pthread_mutex_unlock(&g->mu);
}

static void gcap_destroy(void *impl) {
    gcap_t *g = (gcap_t *)impl;
    if (!g) return;
    gcap_stop(g);
    pthread_cond_destroy(&g->cv);
    pthread_mutex_destroy(&g->mu);
    free(g);
}

static const tr_capture_alt_ops_t k_gnome_capture = {
    .name = "gnome",
    .create = gcap_create,
    .start = gcap_start,
    .stop = gcap_stop,
    .set_show_cursor = gcap_set_show_cursor,
    .request_settle = gcap_request_settle,
    .destroy = gcap_destroy,
};

/* ---------------- displays ---------------- */

static int gdisp_ensure_headless(int w, int h, int fps, float scale, char *out_name, size_t cap) {
    if (!tr_desktop_supports_virtual_displays()) return -1;
    const char *name = "TAILREMOTE";
    /* Automatic virtual display (opt-in): the virtual display becomes the
     * only output. Save the real layout before Mutter rearranges it for the
     * new monitor; resizes keep the layout saved first. */
    bool solo = tr_settings_load_auto_virtual_display() || tr_capture_headless_solo_requested() || tr_mutter_display_saved();
    if (solo && tr_mutter_display_save() != 0) {
        fprintf(stderr, "[tailremote] gnome: could not save the monitor layout; real monitors stay on\n");
        solo = false;
    }
    if (tr_mutter_virtual_ensure(name, w, h, fps) != 0) {
        if (solo && !tr_mutter_virtual_exists(name)) (void)tr_mutter_display_restore();
        return -1;
    }
    if (solo && tr_mutter_display_solo(name, scale > 0 ? scale : 1.0) != 0) {
        fprintf(stderr, "[tailremote] gnome: could not turn the real monitors off\n");
    } else if (solo) {
        tr_run_hook("displays-off");
    }
    if (out_name && cap) snprintf(out_name, cap, "%s", name);
    return 0;
}

static int gdisp_remove_headless(const char *name) {
    int rc = tr_mutter_virtual_remove(name && name[0] ? name : "TAILREMOTE");
    /* Real monitors back exactly as they were (no-op if nothing was saved). */
    if (tr_mutter_display_restore() != 0) {
        fprintf(stderr, "[tailremote] gnome: could not restore the monitor layout\n");
    }
    tr_run_hook("displays-on");
    return rc;
}

static void gdisp_wake_dpms(void) {
    /* org.gnome.Mutter.DisplayConfig.PowerSaveMode: 0 = on. */
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0) return;
    sd_bus_set_property(bus, "org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig",
                        "org.gnome.Mutter.DisplayConfig", "PowerSaveMode", NULL, "i", 0);
    sd_bus_flush_close_unref(bus);
}

static const tr_display_alt_ops_t k_gnome_display = {
    .list_displays = tr_mutter_list_displays,
    .ensure_headless = gdisp_ensure_headless,
    .remove_headless = gdisp_remove_headless,
    .wake_dpms = gdisp_wake_dpms,
};

const tr_capture_alt_ops_t *tr_capture_gnome_ops(void) { return &k_gnome_capture; }
const tr_display_alt_ops_t *tr_display_gnome_ops(void) { return &k_gnome_display; }

#else

const tr_capture_alt_ops_t *tr_capture_gnome_ops(void) { return NULL; }
const tr_display_alt_ops_t *tr_display_gnome_ops(void) { return NULL; }

#endif

#ifndef TAILREMOTE_HAS_X11
const tr_capture_alt_ops_t *tr_capture_x11_ops(void) { return NULL; }
const tr_display_alt_ops_t *tr_display_x11_ops(void) { return NULL; }
#endif

const tr_capture_alt_ops_t *tr_capture_alt_active(void) {
    switch (tr_desktop_backend()) {
    case TR_DESKTOP_GNOME: return tr_capture_gnome_ops();
    case TR_DESKTOP_X11: return tr_capture_x11_ops();
    case TR_DESKTOP_PORTAL: return tr_capture_portal_ops();
    default: return NULL;
    }
}

const tr_display_alt_ops_t *tr_display_alt_active(void) {
    switch (tr_desktop_backend()) {
    case TR_DESKTOP_GNOME: return tr_display_gnome_ops();
    case TR_DESKTOP_X11: return tr_display_x11_ops();
    case TR_DESKTOP_PORTAL: return tr_display_portal_ops();
    default: return NULL;
    }
}
