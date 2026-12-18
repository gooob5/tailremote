#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

/*
 * X11 input via XTEST. Pointer coordinates are mapped onto the selected RandR
 * monitor; keys use evdev keycode + 8 (the xkb "evdev" rules every modern
 * Xorg uses). Text input types keysyms, temporarily binding a spare keycode
 * for keysyms that are not on the current layout (the xdotool technique).
 */

#include "input/tr_input_alt.h"

#ifdef TAILREMOTE_HAS_X11

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Xlib.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <X11/extensions/XTest.h>

#include "input/tr_input_gnome.h" /* tr_keysym_from_codepoint, tr_utf8_next */
#include "tr_input.h"
#include "x11/tr_x11.h"

uint32_t tr_input_dom_code_to_evdev(const char *code);

enum {
    K_LEFTCTRL = 29, K_LEFTSHIFT = 42, K_RIGHTSHIFT = 54, K_LEFTALT = 56,
    K_RIGHTCTRL = 97, K_RIGHTALT = 100, K_LEFTMETA = 125, K_RIGHTMETA = 126,
};

typedef struct {
    pthread_mutex_t mu;
    Display *dpy;
    char display_id[64];
    tr_x11_monitor_t mon;
    bool mon_valid;
    uint64_t pressed[4];
    uint64_t synth[4];
    uint32_t held_buttons;
    double wheel_x, wheel_y;
    double rel_frac_x, rel_frac_y;
} xin_t;

static bool bit_get(const uint64_t b[4], uint32_t k) { return k < 256 && (b[k >> 6] >> (k & 63)) & 1u; }
static void bit_set(uint64_t b[4], uint32_t k, bool on) {
    if (k >= 256) return;
    if (on) b[k >> 6] |= 1ull << (k & 63);
    else b[k >> 6] &= ~(1ull << (k & 63));
}
static bool is_mod(uint32_t k) {
    return k == K_LEFTCTRL || k == K_RIGHTCTRL || k == K_LEFTSHIFT || k == K_RIGHTSHIFT ||
           k == K_LEFTALT || k == K_RIGHTALT || k == K_LEFTMETA || k == K_RIGHTMETA;
}

static bool ensure_dpy(xin_t *x) {
    if (x->dpy) return true;
    x->dpy = (Display *)tr_x11_open();
    if (!x->dpy) return false;
    int ev, er, maj, min;
    if (!XTestQueryExtension(x->dpy, &ev, &er, &maj, &min)) {
        fprintf(stderr, "[input/x11] XTEST extension missing\n");
        tr_x11_close(x->dpy);
        x->dpy = NULL;
        return false;
    }
    x->mon_valid = tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
    return true;
}

static void send_key(xin_t *x, uint32_t evdev, bool down) {
    XTestFakeKeyEvent(x->dpy, evdev + 8, down ? True : False, CurrentTime);
    bit_set(x->pressed, evdev, down);
}

static void *xin_create(const char *display_id) {
    xin_t *x = (xin_t *)calloc(1, sizeof(*x));
    if (!x) return NULL;
    pthread_mutex_init(&x->mu, NULL);
    if (display_id) snprintf(x->display_id, sizeof(x->display_id), "%s", display_id);
    if (!ensure_dpy(x)) {
        pthread_mutex_destroy(&x->mu);
        free(x);
        return NULL;
    }
    return x;
}

static void xin_set_output(void *impl, const char *display_id) {
    xin_t *x = (xin_t *)impl;
    pthread_mutex_lock(&x->mu);
    snprintf(x->display_id, sizeof(x->display_id), "%s", display_id ? display_id : "");
    x->mon_valid = x->dpy && tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
    pthread_mutex_unlock(&x->mu);
}

static void xin_move(void *impl, double nx, double ny) {
    xin_t *x = (xin_t *)impl;
    if (!isfinite(nx)) nx = 0;
    if (!isfinite(ny)) ny = 0;
    nx = nx < 0 ? 0 : nx > 1 ? 1 : nx;
    ny = ny < 0 ? 0 : ny > 1 ? 1 : ny;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        if (!x->mon_valid) x->mon_valid = tr_x11_find_monitor(x->dpy, x->display_id, &x->mon);
        if (x->mon_valid) {
            int px = x->mon.x + (int)lround(nx * (x->mon.width - 1));
            int py = x->mon.y + (int)lround(ny * (x->mon.height - 1));
            XTestFakeMotionEvent(x->dpy, -1, px, py, CurrentTime);
            XFlush(x->dpy);
        }
    }
    pthread_mutex_unlock(&x->mu);
}

static void xin_button(void *impl, uint32_t idx, bool down) {
    xin_t *x = (xin_t *)impl;
    unsigned b = tr_x11_button(idx);
    if (!b) return;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        XTestFakeButtonEvent(x->dpy, b, down ? True : False, CurrentTime);
        XFlush(x->dpy);
        if (down) x->held_buttons |= 1u << idx;
        else x->held_buttons &= ~(1u << idx);
    }
    pthread_mutex_unlock(&x->mu);
}

static void click(Display *d, unsigned b, int n) {
    for (int i = 0; i < n && i < 50; i++) {
        XTestFakeButtonEvent(d, b, True, CurrentTime);
        XTestFakeButtonEvent(d, b, False, CurrentTime);
    }
}

static void xin_wheel(void *impl, double dx, double dy) {
    xin_t *x = (xin_t *)impl;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        int cy = tr_x11_wheel_clicks(&x->wheel_y, dy);
        int cx = tr_x11_wheel_clicks(&x->wheel_x, dx);
        /* X core buttons: 4 up, 5 down, 6 left, 7 right. */
        if (cy > 0) click(x->dpy, 5, cy);
        if (cy < 0) click(x->dpy, 4, -cy);
        if (cx > 0) click(x->dpy, 7, cx);
        if (cx < 0) click(x->dpy, 6, -cx);
        if (cx || cy) XFlush(x->dpy);
    }
    pthread_mutex_unlock(&x->mu);
}

static void xin_key(void *impl, const char *dom_code, bool down, uint8_t mods) {
    xin_t *x = (xin_t *)impl;
    if (!dom_code) return;
    uint32_t k = tr_input_dom_code_to_evdev(dom_code);
    if (k == 0 || k >= 248) return; /* X keycodes stop at 255 */
    pthread_mutex_lock(&x->mu);
    if (!ensure_dpy(x)) {
        pthread_mutex_unlock(&x->mu);
        return;
    }
    if (!is_mod(k) && down) {
        static const struct { uint8_t bit; uint32_t l, r; } mm[] = {
            { TR_MOD_SHIFT, K_LEFTSHIFT, K_RIGHTSHIFT },
            { TR_MOD_CTRL,  K_LEFTCTRL,  K_RIGHTCTRL },
            { TR_MOD_ALT,   K_LEFTALT,   K_RIGHTALT },
            { TR_MOD_META,  K_LEFTMETA,  K_RIGHTMETA },
        };
        for (size_t i = 0; i < sizeof(mm) / sizeof(mm[0]); i++) {
            bool want = (mods & mm[i].bit) != 0;
            bool have = bit_get(x->pressed, mm[i].l) || bit_get(x->pressed, mm[i].r);
            if (want && !have) {
                send_key(x, mm[i].l, true);
                bit_set(x->synth, mm[i].l, true);
            } else if (!want && have && bit_get(x->synth, mm[i].l)) {
                send_key(x, mm[i].l, false);
                bit_set(x->synth, mm[i].l, false);
            }
        }
    }
    if (is_mod(k)) bit_set(x->synth, k, false);
    send_key(x, k, down);
    if (!is_mod(k) && !down) {
        for (uint32_t m = 0; m < 256; m++) {
            if (bit_get(x->synth, m)) {
                send_key(x, m, false);
                bit_set(x->synth, m, false);
            }
        }
    }
    XFlush(x->dpy);
    pthread_mutex_unlock(&x->mu);
}

/* Type one keysym: use an existing keycode (with Shift for level 1) or
 * temporarily bind it to a keycode that has no symbols. */
static void type_keysym(xin_t *x, KeySym sym) {
    Display *d = x->dpy;
    KeyCode kc = XKeysymToKeycode(d, sym);
    if (kc) {
        bool shift = XkbKeycodeToKeysym(d, kc, 0, 0) != sym && XkbKeycodeToKeysym(d, kc, 0, 1) == sym;
        if (XkbKeycodeToKeysym(d, kc, 0, 0) == sym || shift) {
            KeyCode sh = XKeysymToKeycode(d, XK_Shift_L);
            if (shift && sh) XTestFakeKeyEvent(d, sh, True, CurrentTime);
            XTestFakeKeyEvent(d, kc, True, CurrentTime);
            XTestFakeKeyEvent(d, kc, False, CurrentTime);
            if (shift && sh) XTestFakeKeyEvent(d, sh, False, CurrentTime);
            return;
        }
    }
    int minkc = 0, maxkc = 0, per = 0;
    XDisplayKeycodes(d, &minkc, &maxkc);
    KeySym *map = XGetKeyboardMapping(d, (KeyCode)minkc, maxkc - minkc + 1, &per);
    if (!map) return;
    int spare = 0;
    for (int c = maxkc; c >= minkc && !spare; c--) {
        bool empty = true;
        for (int j = 0; j < per; j++) {
            if (map[(c - minkc) * per + j] != NoSymbol) { empty = false; break; }
        }
        if (empty) spare = c;
    }
    XFree(map);
    if (!spare) return;
    KeySym syms[2] = { sym, sym };
    XChangeKeyboardMapping(d, spare, 2, syms, 1);
    XSync(d, False);
    XTestFakeKeyEvent(d, (unsigned)spare, True, CurrentTime);
    XTestFakeKeyEvent(d, (unsigned)spare, False, CurrentTime);
    XSync(d, False);
    KeySym none[2] = { NoSymbol, NoSymbol };
    XChangeKeyboardMapping(d, spare, 2, none, 1);
    XSync(d, False);
}

static void xin_text(void *impl, const char *utf8) {
    xin_t *x = (xin_t *)impl;
    if (!utf8) return;
    size_t len = strnlen(utf8, 4096), off = 0;
    pthread_mutex_lock(&x->mu);
    if (ensure_dpy(x)) {
        while (off < len) {
            uint32_t cp = 0;
            size_t n = tr_utf8_next(utf8 + off, len - off, &cp);
            if (n == 0) break;
            off += n;
            uint32_t sym = tr_keysym_from_codepoint(cp);
            if (sym) type_keysym(x, (KeySym)sym);
        }
        XFlush(x->dpy);
    }
    pthread_mutex_unlock(&x->mu);
}

static void xin_release_all(void *impl) {
    xin_t *x = (xin_t *)impl;
    pthread_mutex_lock(&x->mu);
    if (x->dpy) {
        for (uint32_t i = 0; i < 5; i++) {
            if (x->held_buttons & (1u << i)) XTestFakeButtonEvent(x->dpy, tr_x11_button(i), False, CurrentTime);
        }
        for (uint32_t k = 0; k < 248; k++) {
            if (bit_get(x->pressed, k)) XTestFakeKeyEvent(x->dpy, k + 8, False, CurrentTime);
        }
        XFlush(x->dpy);
    }
    x->held_buttons = 0;
    memset(x->pressed, 0, sizeof(x->pressed));
    memset(x->synth, 0, sizeof(x->synth));
    pthread_mutex_unlock(&x->mu);
}

static void xin_destroy(void *impl) {
    xin_t *x = (xin_t *)impl;
    if (!x) return;
    xin_release_all(x);
    if (x->dpy) tr_x11_close(x->dpy);
    pthread_mutex_destroy(&x->mu);
    free(x);
}

static void xin_move_rel(void *impl, double dx, double dy) {
    xin_t *x = (xin_t *)impl;
    /* XTest moves in whole pixels: carry the fraction to the next event. */
    pthread_mutex_lock(&x->mu);
    x->rel_frac_x += dx;
    x->rel_frac_y += dy;
    int ix = (int)x->rel_frac_x, iy = (int)x->rel_frac_y;
    x->rel_frac_x -= ix;
    x->rel_frac_y -= iy;
    if ((ix || iy) && ensure_dpy(x)) {
        XTestFakeRelativeMotionEvent(x->dpy, ix, iy, CurrentTime);
        XFlush(x->dpy);
    }
    pthread_mutex_unlock(&x->mu);
}

static const tr_input_alt_ops_t k_x11_input = {
    "x11", xin_create, xin_set_output, xin_move, xin_button, xin_wheel, xin_key, xin_text,
    xin_release_all, xin_destroy, xin_move_rel,
};

const tr_input_alt_ops_t *tr_input_x11_ops(void) { return &k_x11_input; }

#endif /* TAILREMOTE_HAS_X11 */
