#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * X11 capture: MIT-SHM XShmGetImage of the selected RandR monitor, driven by
 * DAMAGE (plus a slow safety refresh), with the cursor composited from
 * XFixesGetCursorImage when requested. Frames are XRGB8888 in shared memory.
 */

#include "capture/tr_capture_alt.h"

#ifdef TAILREMOTE_HAS_X11

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <time.h>

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xdamage.h>
#include <X11/extensions/Xfixes.h>
#include <X11/extensions/dpms.h>

#include "x11/tr_x11.h"

#define DRM_XRGB8888 0x34325258u

typedef struct {
    char display_id[64];
    int fps;
    tr_frame_cb on_frame;
    void *userdata;

    pthread_t thread;
    bool started;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool stop;
    atomic_bool show_cursor;
    atomic_bool settle;
} xcap_t;

typedef struct {
    Display *dpy;
    Window root;
    XImage *img;
    XShmSegmentInfo shm;
    bool use_shm;
    tr_x11_monitor_t mon;
    Damage damage;
    int damage_ev;
    bool have_fixes;
} xstate_t;

static int64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static void free_image(xstate_t *st) {
    if (!st->img) return;
    if (st->use_shm) {
        XShmDetach(st->dpy, &st->shm);
        XSync(st->dpy, False);
        st->img->data = NULL;
        XDestroyImage(st->img);
        shmdt(st->shm.shmaddr);
    } else {
        XDestroyImage(st->img);
    }
    st->img = NULL;
}

static bool alloc_image(xstate_t *st) {
    int scr = DefaultScreen(st->dpy);
    Visual *vis = DefaultVisual(st->dpy, scr);
    int depth = DefaultDepth(st->dpy, scr);
    if (st->use_shm) {
        memset(&st->shm, 0, sizeof(st->shm));
        st->img = XShmCreateImage(st->dpy, vis, (unsigned)depth, ZPixmap, NULL, &st->shm,
                                  (unsigned)st->mon.width, (unsigned)st->mon.height);
        if (!st->img) return false;
        st->shm.shmid = shmget(IPC_PRIVATE, (size_t)st->img->bytes_per_line * st->img->height,
                               IPC_CREAT | 0600);
        if (st->shm.shmid < 0) { XDestroyImage(st->img); st->img = NULL; return false; }
        st->shm.shmaddr = st->img->data = shmat(st->shm.shmid, NULL, 0);
        /* Mark for removal now: the segment disappears when both sides detach,
         * even if this process crashes. */
        shmctl(st->shm.shmid, IPC_RMID, NULL);
        if (st->shm.shmaddr == (char *)-1) { st->img->data = NULL; XDestroyImage(st->img); st->img = NULL; return false; }
        st->shm.readOnly = False;
        if (!XShmAttach(st->dpy, &st->shm)) {
            shmdt(st->shm.shmaddr);
            st->img->data = NULL;
            XDestroyImage(st->img);
            st->img = NULL;
            return false;
        }
        XSync(st->dpy, False);
    }
    return true;
}

static bool grab(xstate_t *st) {
    if (st->use_shm) {
        return XShmGetImage(st->dpy, st->root, st->img, st->mon.x, st->mon.y, AllPlanes) != 0;
    }
    if (st->img) XDestroyImage(st->img);
    st->img = XGetImage(st->dpy, st->root, st->mon.x, st->mon.y, (unsigned)st->mon.width,
                        (unsigned)st->mon.height, AllPlanes, ZPixmap);
    return st->img != NULL;
}

static bool image_is_xrgb(const XImage *img) {
    return img && img->bits_per_pixel == 32 && img->byte_order == LSBFirst &&
           img->red_mask == 0xff0000 && img->green_mask == 0x00ff00 && img->blue_mask == 0x0000ff;
}

static void composite_cursor(xstate_t *st) {
    if (!st->have_fixes) return;
    XFixesCursorImage *ci = XFixesGetCursorImage(st->dpy);
    if (!ci) return;
    /* `pixels` is unsigned long[]; pack to 32-bit ARGB. */
    size_t n = (size_t)ci->width * ci->height;
    uint32_t stackbuf[64 * 64];
    uint32_t *argb = n <= 64 * 64 ? stackbuf : (uint32_t *)malloc(n * 4);
    if (argb) {
        for (size_t i = 0; i < n; i++) argb[i] = (uint32_t)ci->pixels[i];
        tr_x11_blend_cursor((uint8_t *)st->img->data, st->mon.width, st->mon.height,
                            st->img->bytes_per_line, argb, ci->width, ci->height,
                            ci->x - ci->xhot - st->mon.x, ci->y - ci->yhot - st->mon.y);
        if (argb != stackbuf) free(argb);
    }
    XFree(ci);
}

static void teardown(xstate_t *st) {
    if (!st->dpy) return;
    free_image(st);
    if (st->damage) XDamageDestroy(st->dpy, st->damage);
    tr_x11_close(st->dpy);
    memset(st, 0, sizeof(*st));
}

static bool setup(xcap_t *c, xstate_t *st) {
    memset(st, 0, sizeof(*st));
    st->dpy = (Display *)tr_x11_open();
    if (!st->dpy) return false;
    st->root = DefaultRootWindow(st->dpy);
    if (!tr_x11_find_monitor(st->dpy, c->display_id, &st->mon)) {
        teardown(st);
        return false;
    }
    st->use_shm = XShmQueryExtension(st->dpy) == True;
    if (st->use_shm && !alloc_image(st)) st->use_shm = false; /* e.g. remote X server */
    int err = 0, fev = 0, ferr = 0;
    if (XDamageQueryExtension(st->dpy, &st->damage_ev, &err)) {
        st->damage = XDamageCreate(st->dpy, st->root, XDamageReportNonEmpty);
    }
    st->have_fixes = XFixesQueryExtension(st->dpy, &fev, &ferr) == True;
    if (!grab(st) || !image_is_xrgb(st->img)) {
        fprintf(stderr, "[capture/x11] unsupported visual or grab failed on %s\n", st->mon.name);
        teardown(st);
        return false;
    }
    fprintf(stderr, "[capture/x11] %s %dx%d+%d+%d shm=%d damage=%d\n", st->mon.name, st->mon.width,
            st->mon.height, st->mon.x, st->mon.y, st->use_shm, st->damage != 0);
    return true;
}

static bool wait_until(xcap_t *c, int64_t deadline_us) {
    pthread_mutex_lock(&c->mu);
    while (!c->stop) {
        int64_t now = now_us();
        if (now >= deadline_us) break;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        int64_t left = deadline_us - now;
        ts.tv_sec += left / 1000000;
        ts.tv_nsec += (left % 1000000) * 1000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&c->cv, &c->mu, &ts);
    }
    bool stop = c->stop;
    pthread_mutex_unlock(&c->mu);
    return !stop;
}

static void *capture_main(void *arg) {
    xcap_t *c = (xcap_t *)arg;
    int backoff_ms = 250;
    while (true) {
        xstate_t st;
        if (!setup(c, &st)) {
            if (!wait_until(c, now_us() + (int64_t)backoff_ms * 1000)) return NULL;
            if (backoff_ms < 4000) backoff_ms *= 2;
            continue;
        }
        backoff_ms = 250;
        const int64_t interval = 1000000 / (c->fps > 0 ? c->fps : 60);
        int64_t next = now_us(), last_emit = 0, last_geom_check = now_us();
        bool dirty = true;
        int last_px = -1, last_py = -1;
        bool broken = false;
        while (!broken) {
            if (!wait_until(c, next)) { teardown(&st); return NULL; }
            next += interval;
            int64_t now = now_us();
            if (next < now) next = now + interval; /* fell behind: do not burst */

            while (XPending(st.dpy)) {
                XEvent ev;
                XNextEvent(st.dpy, &ev);
                if (st.damage && ev.type == st.damage_ev + XDamageNotify) dirty = true;
            }
            if (st.damage && dirty) XDamageSubtract(st.dpy, st.damage, None, None);

            bool show_cursor = atomic_load(&c->show_cursor);
            if (show_cursor) {
                Window r, ch;
                int rx = 0, ry = 0, wx, wy;
                unsigned mask;
                if (XQueryPointer(st.dpy, st.root, &r, &ch, &rx, &ry, &wx, &wy, &mask) &&
                    (rx != last_px || ry != last_py)) {
                    dirty = true;
                    last_px = rx;
                    last_py = ry;
                }
            }
            /* Without DAMAGE poll at full rate; with it, a 2 fps safety
             * refresh covers compositors that bypass root damage. */
            if (!st.damage || now - last_emit > 500000) dirty = true;

            if (now - last_geom_check > 1000000) {
                last_geom_check = now;
                tr_x11_monitor_t m;
                if (!tr_x11_find_monitor(st.dpy, c->display_id, &m)) { broken = true; break; }
                if (m.x != st.mon.x || m.y != st.mon.y || m.width != st.mon.width || m.height != st.mon.height) {
                    fprintf(stderr, "[capture/x11] %s changed to %dx%d, reopening\n", m.name, m.width, m.height);
                    broken = true;
                    break;
                }
            }

            bool settle = atomic_exchange(&c->settle, false);
            if (!dirty && !settle) continue;
            if (dirty && !grab(&st)) { broken = true; break; }
            if (show_cursor && dirty) composite_cursor(&st);
            tr_frame_t f;
            memset(&f, 0, sizeof(f));
            f.width = (uint32_t)st.mon.width;
            f.height = (uint32_t)st.mon.height;
            f.stride = (uint32_t)st.img->bytes_per_line;
            f.drm_format = DRM_XRGB8888;
            f.dmabuf_fd = -1;
            f.shm_data = (const uint8_t *)st.img->data;
            f.shm_size = (size_t)st.img->bytes_per_line * st.img->height;
            f.pts_us = now;
            f.is_settle = settle && !dirty;
            c->on_frame(&f, c->userdata);
            last_emit = now;
            dirty = false;
        }
        teardown(&st);
    }
}

static void *xcap_create(const char *display_id, int fps, tr_frame_cb cb, void *ud) {
    xcap_t *c = (xcap_t *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    if (display_id) snprintf(c->display_id, sizeof(c->display_id), "%s", display_id);
    c->fps = fps > 0 ? fps : 60;
    c->on_frame = cb;
    c->userdata = ud;
    pthread_mutex_init(&c->mu, NULL);
    pthread_cond_init(&c->cv, NULL);
    atomic_init(&c->show_cursor, false);
    atomic_init(&c->settle, false);
    return c;
}

static int xcap_start(void *impl) {
    xcap_t *c = (xcap_t *)impl;
    if (!c || c->started) return -1;
    /* Fail fast when the requested monitor does not exist. */
    void *dpy = tr_x11_open();
    if (!dpy) return -1;
    tr_x11_monitor_t m;
    bool ok = tr_x11_find_monitor(dpy, c->display_id, &m);
    tr_x11_close(dpy);
    if (!ok) return -1;
    c->stop = false;
    if (pthread_create(&c->thread, NULL, capture_main, c) != 0) return -1;
    c->started = true;
    return 0;
}

static void xcap_stop(void *impl) {
    xcap_t *c = (xcap_t *)impl;
    if (!c || !c->started) return;
    pthread_mutex_lock(&c->mu);
    c->stop = true;
    pthread_cond_broadcast(&c->cv);
    pthread_mutex_unlock(&c->mu);
    pthread_join(c->thread, NULL);
    c->started = false;
}

static void xcap_set_show_cursor(void *impl, bool show) {
    xcap_t *c = (xcap_t *)impl;
    if (c) atomic_store(&c->show_cursor, show);
}

static void xcap_request_settle(void *impl) {
    xcap_t *c = (xcap_t *)impl;
    if (c) atomic_store(&c->settle, true);
}

static void xcap_destroy(void *impl) {
    xcap_t *c = (xcap_t *)impl;
    if (!c) return;
    xcap_stop(c);
    pthread_cond_destroy(&c->cv);
    pthread_mutex_destroy(&c->mu);
    free(c);
}

static const tr_capture_alt_ops_t k_x11_capture = {
    .name = "x11",
    .create = xcap_create,
    .start = xcap_start,
    .stop = xcap_stop,
    .set_show_cursor = xcap_set_show_cursor,
    .request_settle = xcap_request_settle,
    .destroy = xcap_destroy,
};

/* ---------------- displays ---------------- */

static int xdisp_list(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return 0;
    void *dpy = tr_x11_open();
    if (!dpy) return 0;
    tr_x11_monitor_t mons[16];
    int n = tr_x11_monitors(dpy, mons, 16);
    tr_x11_close(dpy);
    if (n > max_out) n = max_out;
    for (int i = 0; i < n; i++) {
        tr_display_t *d = &out[i];
        memset(d, 0, sizeof(*d));
        snprintf(d->id, sizeof(d->id), "%s", mons[i].name);
        snprintf(d->name, sizeof(d->name), "%s", mons[i].name);
        d->x = mons[i].x;
        d->y = mons[i].y;
        d->width = mons[i].width;
        d->height = mons[i].height;
        d->refresh_hz = mons[i].refresh_hz;
        d->scale = 1.0f; /* X11 has no per-monitor scale */
        d->primary = mons[i].primary;
        d->headless = false;
    }
    return n;
}

static int xdisp_ensure_headless(int w, int h, int fps, float scale, char *out_name, size_t cap) {
    /* Creating outputs needs a dummy/virtual driver on Xorg; not supported. */
    (void)w; (void)h; (void)fps; (void)scale; (void)out_name; (void)cap;
    return -1;
}

static int xdisp_remove_headless(const char *name) {
    (void)name;
    return -1;
}

static void xdisp_wake_dpms(void) {
    Display *dpy = (Display *)tr_x11_open();
    if (!dpy) return;
    int ev, er;
    if (DPMSQueryExtension(dpy, &ev, &er) && DPMSCapable(dpy)) DPMSForceLevel(dpy, DPMSModeOn);
    XResetScreenSaver(dpy);
    XForceScreenSaver(dpy, ScreenSaverReset);
    XSync(dpy, False);
    tr_x11_close(dpy);
}

static const tr_display_alt_ops_t k_x11_display = {
    .list_displays = xdisp_list,
    .ensure_headless = xdisp_ensure_headless,
    .remove_headless = xdisp_remove_headless,
    .wake_dpms = xdisp_wake_dpms,
};

const tr_capture_alt_ops_t *tr_capture_x11_ops(void) { return &k_x11_capture; }
const tr_display_alt_ops_t *tr_display_x11_ops(void) { return &k_x11_display; }

#endif /* TAILREMOTE_HAS_X11 */
